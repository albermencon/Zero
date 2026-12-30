#include "pch.h"
#include <Engine/Graphics/RenderInterface.h>
#include "Graphics/Renderer/RenderInterfaceImpl.h"
#include "Graphics/Renderer/Renderer.h"
#include "Graphics/core/Buffer.h"
#include <Engine/Log.h>
#include <Engine/Thread/ScopedLock.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <utility>

namespace Zero
{
    namespace
    {
        [[nodiscard]] uint32_t GetSupportedColorBpp(PixelFormat fmt) noexcept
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

        struct MappedBufferLease
        {
            BufferMetadata* meta = nullptr;
            void* ptr = nullptr;

            MappedBufferLease() = default;
            MappedBufferLease(BufferMetadata* metaIn, void* ptrIn) noexcept
                : meta(metaIn), ptr(ptrIn)
            {
            }
            MappedBufferLease(const MappedBufferLease&) = delete;
            MappedBufferLease& operator=(const MappedBufferLease&) = delete;
            MappedBufferLease(MappedBufferLease&& other) noexcept
                : meta(std::exchange(other.meta, nullptr)), ptr(std::exchange(other.ptr, nullptr))
            {
            }
            MappedBufferLease& operator=(MappedBufferLease&& other) noexcept
            {
                if (this != &other)
                {
                    if (meta)
                        meta->activeHostAccess.fetch_sub(1u, std::memory_order_release);
                    meta = std::exchange(other.meta, nullptr);
                    ptr = std::exchange(other.ptr, nullptr);
                }
                return *this;
            }
            ~MappedBufferLease()
            {
                if (meta)
                    meta->activeHostAccess.fetch_sub(1u, std::memory_order_release);
            }

            explicit operator bool() const noexcept { return ptr != nullptr; }
        };

        [[nodiscard]] MappedBufferLease AcquireMappedBuffer(BufferHandle handle, uint64_t byteSize, uint64_t offset, uint8_t requiredAccess) noexcept
        {
            if (!handle.IsValid() || byteSize == 0)
                return {};

            auto& impl = RenderInterfaceImpl::Get();
            const uint32_t idx = handle.GetIndex();
            if (idx == 0 || idx >= impl.bufferMeta.size())
                return {};

            if (impl.bufferRegistry.GetState(handle) != ResourceState::Ready)
                return {};

            auto& meta = impl.bufferMeta[idx];
            meta.activeHostAccess.fetch_add(1u, std::memory_order_acq_rel);
            MappedBufferLease lease{ &meta, nullptr };

            if (impl.bufferRegistry.GetState(handle) != ResourceState::Ready)
                return {};

            void* ptr = meta.mappedPtr.load(std::memory_order_acquire);
            const uint64_t capacity = meta.byteSize.load(std::memory_order_acquire);
            const uint8_t access = meta.hostAccess.load(std::memory_order_acquire);
            if (!ptr || (access & requiredAccess) == 0 || offset > capacity || byteSize > capacity - offset)
                return {};

            lease.ptr = static_cast<uint8_t*>(ptr) + offset;
            return lease;
        }

        template <typename RequestT, typename DescT, typename QueueT>
        PipelineHandle EnqueuePipelineRequest(RenderInterfaceImpl& impl, QueueT& queue, const DescT& desc)
        {
            PipelineHandle handle = impl.pipelineRegistry.Allocate();
            if (handle.IsValid())
            {
#ifdef ZERO_DEBUG
                if (desc.debugName)
                    impl.pipelineRegistry.SetDebugName(handle.GetIndex(), desc.debugName);
#endif
                RequestT req{ handle, desc };
                req.desc.debugName = nullptr;
#if defined(ZERO_DEBUG) || defined(ZERO_ENABLE_PROFILING)
                if (desc.debugName)
                    req.ownedDebugName = desc.debugName;
#endif
                Zero::ScopedLock lock(impl.queueMutex);
                queue.push_back(std::move(req));
            }
            return handle;
        }
    }
    RenderInterface& RenderInterface::Get()
    {
        static RenderInterface instance;
        return instance;
    }

    BufferHandle RenderInterface::CreateBuffer(const BufferDesc& desc)
    {
        auto& impl = RenderInterfaceImpl::Get();
        BufferHandle handle = impl.bufferRegistry.Allocate();
        
        if (handle.IsValid())
        {
#ifdef ZERO_DEBUG
            if (desc.debugName)
                impl.bufferRegistry.SetDebugName(handle.GetIndex(), desc.debugName);
#endif

            BufferCreateRequest req{ handle, desc, {} };
            if (desc.initialData && desc.initialDataSize > 0)
            {
                auto* src = static_cast<const uint8_t*>(desc.initialData);
                req.ownedInitialData.assign(src, src + desc.initialDataSize);
            }
            req.desc.initialData = nullptr;

            Zero::ScopedLock lock(impl.queueMutex);
            impl.pendingBuffers.push_back(std::move(req));
        }
        return handle;
    }

    void RenderInterface::UpdateBuffer(BufferHandle handle, const BufferUpdate& update)
    {
        if (!handle.IsValid() || !update.data || update.size == 0) return;

        auto& impl = RenderInterfaceImpl::Get();
        BufferOpRequest req;
        req.type = BufferOpRequest::Type::Update;
        req.dst = handle;
        req.dstOffset = update.dstOffset;
        req.size = update.size;
        const auto* src = static_cast<const uint8_t*>(update.data);
        req.data.assign(src, src + update.size);

        Zero::ScopedLock lock(impl.queueMutex);
        impl.pendingBufferOps.push_back(std::move(req));
    }

    void RenderInterface::CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t byteSize, uint64_t srcOffset, uint64_t dstOffset)
    {
        if (!src.IsValid() || !dst.IsValid() || byteSize == 0)
            return;

        if (srcOffset > (std::numeric_limits<uint64_t>::max)() - byteSize ||
            dstOffset > (std::numeric_limits<uint64_t>::max)() - byteSize)
        {
            ZERO_CORE_ERROR("RenderInterface::CopyBuffer offset/size overflow");
            return;
        }

        if (src == dst && srcOffset < dstOffset + byteSize && dstOffset < srcOffset + byteSize)
        {
            ZERO_CORE_ERROR("RenderInterface::CopyBuffer rejected overlapping self-copy");
            return;
        }

        auto& impl = RenderInterfaceImpl::Get();
        const ResourceState srcState = impl.bufferRegistry.GetState(src);
        const ResourceState dstState = impl.bufferRegistry.GetState(dst);
        if ((srcState != ResourceState::Pending && srcState != ResourceState::Ready) ||
            (dstState != ResourceState::Pending && dstState != ResourceState::Ready))
        {
            ZERO_CORE_ERROR("RenderInterface::CopyBuffer called on non-live handle (src={}, dst={})",
                            src.GetId(), dst.GetId());
            return;
        }

        BufferOpRequest req;
        req.type = BufferOpRequest::Type::Copy;
        req.src = src;
        req.dst = dst;
        req.srcOffset = srcOffset;
        req.dstOffset = dstOffset;
        req.size = byteSize;

        Zero::ScopedLock lock(impl.queueMutex);
        impl.pendingBufferOps.push_back(std::move(req));
    }

    void RenderInterface::DestroyBuffer(BufferHandle handle)
    {
        auto& impl = RenderInterfaceImpl::Get();
        impl.bufferRegistry.Deallocate(handle);
        
        Zero::ScopedLock lock(impl.queueMutex);
        impl.pendingDestroys.push_back({ handle.value, ResourceDestroyRequest::Type::Buffer });
    }

    MeshHandle RenderInterface::CreateMesh(const MeshDesc& desc)
    {
        MeshHandle mesh;
        if (desc.vertexData)
        {
            BufferDesc vdesc = BufferDesc::Vertex(desc.vertexBytes, desc.debugName);
            vdesc.initialData = desc.vertexData;
            vdesc.initialDataSize = desc.vertexBytes;
            mesh.vertexBuffer = CreateBuffer(vdesc);
        }
        if (desc.indexData)
        {
            BufferDesc idesc = BufferDesc::Index(desc.indexBytes, desc.debugName);
            idesc.initialData = desc.indexData;
            idesc.initialDataSize = desc.indexBytes;
            mesh.indexBuffer = CreateBuffer(idesc);
        }
        return mesh;
    }

    void RenderInterface::DestroyMesh(MeshHandle handle)
    {
        if (handle.vertexBuffer.IsValid()) DestroyBuffer(handle.vertexBuffer);
        if (handle.indexBuffer.IsValid()) DestroyBuffer(handle.indexBuffer);
    }

    TextureHandle RenderInterface::CreateTexture(const ImageDesc& desc)
    {
        auto& impl = RenderInterfaceImpl::Get();
        constexpr uint32_t kMaxDimension = 16384;
        constexpr uint32_t kMaxDimension3D = 2048;
        constexpr uint32_t kMaxArrayLayers = 2048;

        const uint32_t bpp = GetSupportedColorBpp(desc.format);
        const bool is2D = (desc.type == ImageType::Image2D);
        const bool is3D = (desc.type == ImageType::Image3D);
        const bool validDims = is2D
            ? (desc.width > 0 && desc.height > 0 && desc.width <= kMaxDimension && desc.height <= kMaxDimension && desc.depth == 1)
            : (is3D && desc.width > 0 && desc.height > 0 && desc.depth > 0 &&
               desc.width <= kMaxDimension3D && desc.height <= kMaxDimension3D && desc.depth <= kMaxDimension3D &&
               desc.arrayLayers == 1 && !desc.isArray && !desc.isCubeCompatible && !hasUsage(desc.usage, ImageUsage::Storage));
        if (!validDims ||
            desc.arrayLayers == 0 || desc.arrayLayers > kMaxArrayLayers ||
            desc.samples != SampleCount::Count1 ||
            (desc.isCubeCompatible && (desc.width != desc.height || desc.arrayLayers != 6 || desc.isArray || hasUsage(desc.usage, ImageUsage::Storage))) ||
            desc.isDepthFormat() ||
            !hasUsage(desc.usage, ImageUsage::Sampled) ||
            bpp == 0)
        {
            ZERO_CORE_ERROR("RenderInterface::CreateTexture rejected unsupported ImageDesc ({}x{}x{}, layers={}, format={})",
                            desc.width, desc.height, desc.depth, desc.arrayLayers, static_cast<uint32_t>(desc.format));
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return TextureHandle{ 0 };
        }

        const uint32_t maxExtent = is3D ? std::max({ desc.width, desc.height, desc.depth }) : std::max(desc.width, desc.height);
        const uint32_t maxMips = std::bit_width(maxExtent);
        const uint32_t resolvedMipLevels = desc.mipLevels == 0 ? maxMips : std::min(desc.mipLevels, maxMips);

        const uint64_t slicePixels = static_cast<uint64_t>(desc.width) * static_cast<uint64_t>(desc.height);
        const uint64_t sliceCount = is3D ? static_cast<uint64_t>(desc.depth) : static_cast<uint64_t>(desc.arrayLayers);
        if (slicePixels > (std::numeric_limits<uint64_t>::max() / sliceCount) ||
            (slicePixels * sliceCount) > (std::numeric_limits<uint64_t>::max() / bpp))
        {
            ZERO_CORE_ERROR("RenderInterface::CreateTexture size overflow");
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return TextureHandle{ 0 };
        }

        TextureHandle handle = impl.textureRegistry.Allocate();
        if (!handle.IsValid())
        {
            ZERO_CORE_ERROR("RenderInterface::CreateTexture registry exhausted");
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return TextureHandle{ 0 };
        }

        const uint32_t idx = handle.GetIndex();
#ifdef ZERO_DEBUG
        if (desc.debugName)
            impl.textureRegistry.SetDebugName(idx, desc.debugName);
#endif

        TextureOpRequest req{};
        req.type = TextureOpRequest::Type::Create;
        req.handle = handle;
        req.desc = desc;
        req.desc.mipLevels = resolvedMipLevels;
        if (desc.debugName)
            req.ownedDebugName = desc.debugName;
        req.desc.debugName = nullptr;

        Zero::ScopedLock lock(impl.queueMutex);
        auto& meta = impl.textureMeta[idx];
        meta.width = desc.width;
        meta.height = desc.height;
        meta.depth = desc.depth;
        meta.mipLevels.store(resolvedMipLevels, std::memory_order_release);
        meta.arrayLayers = desc.arrayLayers;
        meta.format = desc.format;
        meta.generation = handle.GetGeneration();
        meta.alive = true;
        meta.stagedUpdates = 0;
        for (auto& slot : meta.storageBindlessIndices)
            slot.store(UINT32_MAX, std::memory_order_release);
        impl.pendingTextureOps.push_back(std::move(req));
        impl.pendingTextureCreates.fetch_add(1, std::memory_order_relaxed);
        return handle;
    }

    void RenderInterface::UpdateTexture(TextureHandle handle, const TextureUpdate& update)
    {
        auto& impl = RenderInterfaceImpl::Get();
        if (!handle.IsValid() || !update.data || update.dataSize == 0 ||
            update.width == 0 || update.height == 0 || update.depth == 0)
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture invalid parameters");
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const ResourceState state = impl.textureRegistry.GetState(handle);
        if (state != ResourceState::Pending && state != ResourceState::Ready)
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture called on non-live handle {}", handle.GetId());
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const uint32_t idx = handle.GetIndex();
        if (idx == 0 || idx >= impl.textureMeta.size())
        {
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        Zero::ScopedLock lock(impl.queueMutex);
        const TextureMetadata& meta = impl.textureMeta[idx];
        if (!meta.alive || meta.generation != handle.GetGeneration())
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture stale or destroyed handle {}", handle.GetId());
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const uint32_t mipCount = meta.mipLevels.load(std::memory_order_acquire);
        if (update.mipLevel >= mipCount)
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture mipLevel {} out of bounds (mipLevels={})",
                            update.mipLevel, mipCount);
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        if (update.arrayLayer >= meta.arrayLayers)
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture arrayLayer {} out of bounds (arrayLayers={})",
                            update.arrayLayer, meta.arrayLayers);
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const uint32_t mipWidth = std::max(1u, meta.width >> update.mipLevel);
        const uint32_t mipHeight = std::max(1u, meta.height >> update.mipLevel);
        const uint32_t mipDepth = std::max(1u, meta.depth >> update.mipLevel);
        if (update.dstX > mipWidth || update.dstY > mipHeight || update.dstZ > mipDepth ||
            update.width > mipWidth - update.dstX ||
            update.height > mipHeight - update.dstY ||
            update.depth > mipDepth - update.dstZ)
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture box out of bounds ({},{},{} {}x{}x{} in mip {} {}x{}x{})",
                            update.dstX, update.dstY, update.dstZ, update.width, update.height, update.depth,
                            update.mipLevel, mipWidth, mipHeight, mipDepth);
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const uint32_t bpp = GetSupportedColorBpp(meta.format);
        if (bpp == 0)
        {
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const uint64_t rowBytes = static_cast<uint64_t>(update.width) * bpp;
        const uint64_t stride = update.srcRowPitch == 0 ? rowBytes : static_cast<uint64_t>(update.srcRowPitch);
        if (stride < rowBytes)
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture srcRowPitch {} smaller than row bytes {}", stride, rowBytes);
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        if (update.height > 1 && static_cast<uint64_t>(update.height - 1) > (std::numeric_limits<uint64_t>::max() - rowBytes) / stride)
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture byte size overflow");
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const uint64_t lastSliceBytes = update.height > 1
            ? (static_cast<uint64_t>(update.height - 1) * stride + rowBytes)
            : rowBytes;
        uint64_t srcSliceBytes = 0;
        uint64_t requiredInputBytes = lastSliceBytes;
        if (update.depth > 1)
        {
            if (stride > (std::numeric_limits<uint64_t>::max() / update.height))
            {
                ZERO_CORE_ERROR("RenderInterface::UpdateTexture slice stride overflow");
                impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            srcSliceBytes = stride * update.height;
            if (static_cast<uint64_t>(update.depth - 1) > (std::numeric_limits<uint64_t>::max() - lastSliceBytes) / srcSliceBytes)
            {
                ZERO_CORE_ERROR("RenderInterface::UpdateTexture byte size overflow");
                impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            requiredInputBytes = static_cast<uint64_t>(update.depth - 1) * srcSliceBytes + lastSliceBytes;
        }
        if (update.dataSize < requiredInputBytes)
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture insufficient dataSize {} < required {}", update.dataSize, requiredInputBytes);
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        const uint64_t packedSliceBytes = rowBytes * update.height;
        if (packedSliceBytes > (std::numeric_limits<uint64_t>::max() / update.depth))
        {
            ZERO_CORE_ERROR("RenderInterface::UpdateTexture packed byte size overflow");
            impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const uint64_t packedBytes = packedSliceBytes * update.depth;
        TextureOpRequest req{};
        req.type = TextureOpRequest::Type::Update;
        req.handle = handle;
        req.mipLevel = update.mipLevel;
        req.arrayLayer = update.arrayLayer;
        req.dstX = update.dstX;
        req.dstY = update.dstY;
        req.dstZ = update.dstZ;
        req.width = update.width;
        req.height = update.height;
        req.depth = update.depth;
        req.data.resize(static_cast<size_t>(packedBytes));

        const uint8_t* srcPtr = static_cast<const uint8_t*>(update.data);
        if (stride == rowBytes)
        {
            std::memcpy(req.data.data(), srcPtr, static_cast<size_t>(packedBytes));
        }
        else
        {
            for (uint32_t z = 0; z < update.depth; ++z)
            {
                uint8_t* dstSlice = req.data.data() + static_cast<size_t>(z) * packedSliceBytes;
                const uint8_t* srcSlice = srcPtr + static_cast<size_t>(z) * srcSliceBytes;
                for (uint32_t row = 0; row < update.height; ++row)
                {
                    std::memcpy(dstSlice + static_cast<size_t>(row) * rowBytes,
                                srcSlice + static_cast<size_t>(row) * stride,
                                static_cast<size_t>(rowBytes));
                }
            }
        }

        impl.pendingTextureOps.push_back(std::move(req));
    }

    void RenderInterface::DestroyTexture(TextureHandle handle)
    {
        if (!handle.IsValid())
            return;

        auto& impl = RenderInterfaceImpl::Get();
        const uint32_t idx = handle.GetIndex();
        if (idx == 0 || idx >= impl.textureMeta.size())
            return;

        impl.textureRegistry.Deallocate(handle);

        Zero::ScopedLock lock(impl.queueMutex);
        TextureMetadata& meta = impl.textureMeta[idx];
        if (meta.alive && meta.generation == handle.GetGeneration())
        {
            meta.alive = false;
            TextureOpRequest req{};
            req.type = TextureOpRequest::Type::Destroy;
            req.handle = handle;
            impl.pendingTextureOps.push_back(std::move(req));
        }
    }

    bool RenderInterface::ReadbackTexture(TextureHandle handle, std::vector<uint8_t>& outBytes)
    {
        return Renderer::Get().ReadbackTexture(handle, outBytes);
    }

    void RenderInterface::ArmFrameCapture()
    {
        Renderer::Get().ArmFrameCapture();
    }

    bool RenderInterface::ReadCapturedFrame(std::vector<uint8_t>& outRgba, uint32_t& outWidth, uint32_t& outHeight)
    {
        return Renderer::Get().ReadCapturedFrame(outRgba, outWidth, outHeight);
    }

    TextureResourceStats RenderInterface::GetTextureResourceStats() const noexcept
    {
        auto& impl = RenderInterfaceImpl::Get();
        TextureResourceStats stats{};
        stats.totalUploadedBytes = impl.totalTextureUploadedBytes.load(std::memory_order_relaxed);
        stats.liveNativeTextures = impl.liveNativeTextures.load(std::memory_order_relaxed);
        stats.pendingTextures = impl.pendingTextureCreates.load(std::memory_order_relaxed);
        stats.retiredPendingFence = impl.retiredTexturesPendingFence.load(std::memory_order_relaxed);
        stats.failedRequests = impl.failedTextureRequests.load(std::memory_order_relaxed);
        return stats;
    }

    PipelineHandle RenderInterface::CreateGraphicsPipeline(const GraphicsPipelineDesc& desc)
    {
        auto& impl = RenderInterfaceImpl::Get();
        return EnqueuePipelineRequest<PipelineCreateRequest>(impl, impl.pendingPipelines, desc);
    }

    PipelineHandle RenderInterface::CreateComputePipeline(const ComputePipelineDesc& desc)
    {
        auto& impl = RenderInterfaceImpl::Get();
        return EnqueuePipelineRequest<ComputePipelineCreateRequest>(impl, impl.pendingComputePipelines, desc);
    }

    void RenderInterface::DestroyPipeline(PipelineHandle handle)
    {
        auto& impl = RenderInterfaceImpl::Get();
        impl.pipelineRegistry.Deallocate(handle);
        
        Zero::ScopedLock lock(impl.queueMutex);
        impl.pendingDestroys.push_back({ handle.value, ResourceDestroyRequest::Type::Pipeline });
    }

    bool RenderInterface::IsReady(BufferHandle handle) const noexcept
    {
        auto& impl = RenderInterfaceImpl::Get();
        return impl.bufferRegistry.GetState(handle) == ResourceState::Ready;
    }

    bool RenderInterface::IsReady(TextureHandle handle) const noexcept
    {
        auto& impl = RenderInterfaceImpl::Get();
        return impl.textureRegistry.GetState(handle) == ResourceState::Ready;
    }

    uint64_t RenderInterface::GetStagedTextureUpdateCount(TextureHandle handle) const noexcept
    {
        auto& impl = RenderInterfaceImpl::Get();
        if (!handle.IsValid() || handle.GetIndex() >= impl.textureMeta.size())
            return 0;
        Zero::ScopedLock lock(impl.queueMutex);
        const auto& meta = impl.textureMeta[handle.GetIndex()];
        return meta.alive && meta.generation == handle.GetGeneration() ? meta.stagedUpdates : 0;
    }

    uint32_t RenderInterface::GetTextureBindlessIndex(TextureHandle handle) const noexcept
    {
        const auto index = handle.GetIndex();
        return handle.IsValid() && index < RenderInterfaceImpl::Get().bindlessCapacity && IsReady(handle)
            ? static_cast<uint32_t>(index) : 0u;
    }

    uint32_t RenderInterface::GetTextureMipCount(TextureHandle handle) const noexcept
    {
        auto& impl = RenderInterfaceImpl::Get();
        const uint32_t idx = handle.GetIndex();
        if (!handle.IsValid() || idx == 0 || idx >= impl.textureMeta.size())
            return 0;
        const ResourceState state = impl.textureRegistry.GetState(handle);
        if (state != ResourceState::Pending && state != ResourceState::Ready)
            return 0;
        const uint32_t mipCount = impl.textureMeta[idx].mipLevels.load(std::memory_order_acquire);
        const ResourceState postState = impl.textureRegistry.GetState(handle);
        return (postState == ResourceState::Pending || postState == ResourceState::Ready) ? mipCount : 0u;
    }

    uint32_t RenderInterface::GetStorageBindlessIndex(TextureHandle handle, uint32_t mipLevel) const noexcept
    {
        auto& impl = RenderInterfaceImpl::Get();
        const uint32_t idx = handle.GetIndex();
        if (!handle.IsValid() || idx == 0 || idx >= impl.textureMeta.size() || mipLevel >= kMaxTextureMipLevels)
            return UINT32_MAX;
        if (!IsReady(handle))
            return UINT32_MAX;
        const auto& meta = impl.textureMeta[idx];
        if (mipLevel >= meta.mipLevels.load(std::memory_order_acquire))
            return UINT32_MAX;
        const uint32_t slot = meta.storageBindlessIndices[mipLevel].load(std::memory_order_acquire);
        return IsReady(handle) ? slot : UINT32_MAX;
    }

    bool RenderInterface::IsReady(PipelineHandle handle) const noexcept
    {
        auto& impl = RenderInterfaceImpl::Get();
        return impl.pipelineRegistry.GetState(handle) == ResourceState::Ready;
    }

    uint64_t RenderInterface::GetBufferDeviceAddress(BufferHandle handle) const noexcept
    {
        if (!handle.IsValid()) return 0;
        auto& impl = RenderInterfaceImpl::Get();
        Buffer* b = impl.bufferRegistry.GetBackendResource(handle);
        if (!b) return 0;
        return b->GetDeviceAddress();
    }

    bool RenderInterface::ReadMappedBuffer(BufferHandle handle, void* outData, uint64_t byteSize, uint64_t offset) const noexcept
    {
        if (!outData)
            return false;
        const MappedBufferLease lease = AcquireMappedBuffer(handle, byteSize, offset, kBufferHostRead);
        if (!lease)
            return false;
        std::memcpy(outData, lease.ptr, static_cast<size_t>(byteSize));
        return true;
    }

    bool RenderInterface::WriteMappedBuffer(BufferHandle handle, const void* data, uint64_t byteSize, uint64_t offset) const noexcept
    {
        if (!data)
            return false;
        const MappedBufferLease lease = AcquireMappedBuffer(handle, byteSize, offset, kBufferHostWrite);
        if (!lease)
            return false;
        std::memcpy(lease.ptr, data, static_cast<size_t>(byteSize));
        return true;
    }

    FrameAllocation RenderInterface::AllocateFrameBuffer(FrameData& frame, uint64_t byteSize, uint64_t alignment) const noexcept
    {
        return Renderer::Get().AllocateFrameBuffer(frame, byteSize, alignment);
    }

    FrameAllocation RenderInterface::UploadFrameBuffer(FrameData& frame, const void* data, uint64_t byteSize, uint64_t alignment) const noexcept
    {
        if (!data || byteSize == 0)
            return {};
        FrameAllocation alloc = AllocateFrameBuffer(frame, byteSize, alignment);
        if (!alloc)
            return {};
        std::memcpy(alloc.mappedPtr, data, static_cast<size_t>(byteSize));
        return alloc;
    }

    RenderInterface::RenderGraphStats RenderInterface::GetRenderGraphStats() const noexcept
    {
        auto& impl = RenderInterfaceImpl::Get();
        RenderGraphStats stats{};
        stats.lastScopeCount = impl.rgLastScopeCount.load(std::memory_order_relaxed);
        stats.lastBarrierCount = impl.rgLastBarrierCount.load(std::memory_order_relaxed);
        stats.lastTransientBytes = impl.rgLastTransientBytes.load(std::memory_order_relaxed);
        stats.peakTransientBytes = impl.rgPeakTransientBytes.load(std::memory_order_relaxed);
        stats.fallbackCount = impl.rgFallbackCount.load(std::memory_order_relaxed);
        stats.transientStoragePerSlot = impl.rgTransientStoragePerSlot.load(std::memory_order_relaxed);
        stats.persistentStorageCapacity = impl.rgPersistentStorageCapacity.load(std::memory_order_relaxed);
        stats.persistentStorageUsed = impl.rgPersistentStorageUsed.load(std::memory_order_relaxed);
        stats.transientImageAllocations = impl.rgTransientImageAllocations.load(std::memory_order_relaxed);
        return stats;
    }

    bool RenderInterface::SupportsSceneDepthSampling() const noexcept
    {
        return RenderInterfaceImpl::Get().supportsSceneDepthSampling;
    }

    bool RenderInterface::SupportsStorageImages() const noexcept
    {
        return RenderInterfaceImpl::Get().supportsStorageImages;
    }

    bool RenderInterface::SupportsMeshShaders() const noexcept
    {
        return RenderInterfaceImpl::Get().supportsMeshShaders;
    }

    RHI::FrameTimingStats RenderInterface::GetFrameTimings() const
    {
        return Renderer::Get().GetFrameTimings();
    }

    void RenderInterface::SetGpuProfilerEnabled(bool enabled)
    {
        Renderer::Get().SetGpuProfilerEnabled(enabled);
    }

    void RenderInterface::ToggleGpuProfilePipelineExpanded(uint32_t pipelineId)
    {
        Renderer::Get().ToggleGpuProfilePipelineExpanded(pipelineId);
    }

    bool RenderInterface::IsGpuProfilerEnabled() const noexcept
    {
        return Renderer::Get().IsGpuProfilerEnabled();
    }

    uint64_t RenderInterface::GetLastSubmittedEpoch() const noexcept
    {
        return Renderer::Get().GetLastSubmittedEpoch();
    }

    uint64_t RenderInterface::GetCompletedGpuEpoch() const noexcept
    {
        return Renderer::Get().GetCompletedGpuEpoch();
    }
}
