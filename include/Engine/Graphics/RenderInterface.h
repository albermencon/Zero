#pragma once
#include <Engine/Core.h>
#include <Engine/Graphics/ResourceHandle.h>
#include <Engine/Graphics/RenderResources.h>
#include <Engine/Graphics/ImageDesc.h>
#include <Engine/Graphics/PipelineDesc.h>
#include <Engine/Graphics/RHITypes.h>
#include <vector>

namespace Zero
{
    struct FrameData;

    struct FrameAllocation
    {
        uint64_t offset = 0;
        uint64_t size = 0;
        uint64_t deviceAddress = 0;
        void* mappedPtr = nullptr;

        [[nodiscard]] explicit operator bool() const noexcept { return mappedPtr != nullptr; }
    };

    // RenderInterface
    //
    //   Single public entry point for all GPU resource operations.
    //   Call from any thread (MainThread, WorkerThreads).
    //
    //   CREATION — deferred, non-blocking:
    //     Returns a Handle immediately (state = Pending).
    //     RenderThread materialises the resource on its next iteration.
    //     Safe to store in FrameData from the NEXT frame onwards
    //     (use IsReady() to guard first use).
    //
    //   DESTRUCTION — deferred:
    //     Handle is marked Invalid immediately.
    //     RenderThread destroys the backing resource once it is no longer
    //     in-flight (after MAX_FRAMES_IN_FLIGHT frames).
    //
    //   UPLOAD — enqueued, same-frame drain:
    //     UpdateBuffer / UpdateTexture enqueue an UploadRequest.
    //     The MainThread drains all pending uploads into FrameData during
    //     OnBuildFrame. Data pointers must remain valid until that drain.
    //     For async worker uploads, copy data into a staging buffer first.
    //
    //   PIPELINE — deferred, cached:
    //     Pipelines are expensive. CreatePipeline is fire-and-forget;
    //     the RenderThread compiles the PSO asynchronously.
    //     IsReady() on the handle reflects compilation status.
    class ZERO_API RenderInterface
    {
    public:
        static RenderInterface& Get();

        // Buffers

        // Allocate a GPU buffer. If desc.initialData is set, an upload is
        // enqueued automatically for the next frame.
        [[nodiscard]] BufferHandle  CreateBuffer(const BufferDesc& desc);

        // Enqueue a CPU→GPU write. Handle must be valid (not necessarily Ready —
        // the upload will execute after creation if both land in the same frame).
        void UpdateBuffer(BufferHandle handle, const BufferUpdate& update);

        // Enqueue a GPU→GPU copy. Both handles must be valid (not necessarily Ready —
        // the copy executes after creation if created earlier in the same frame).
        void CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t byteSize, uint64_t srcOffset = 0, uint64_t dstOffset = 0);

        void DestroyBuffer(BufferHandle handle);

        // Meshes

        // Allocates vertex + index buffers and enqueues their uploads.
        // Convenience wrapper over two CreateBuffer + UpdateBuffer calls.
        [[nodiscard]] MeshHandle    CreateMesh(const MeshDesc& desc);

        void DestroyMesh(MeshHandle handle);

        // Textures

        [[nodiscard]] TextureHandle CreateTexture(const ImageDesc& desc);

        // Upload one mip/layer slice. desc.initialData on ImageDesc is NOT
        // supported for textures — use UpdateTexture explicitly.
        void UpdateTexture(TextureHandle handle, const TextureUpdate& update);

        void DestroyTexture(TextureHandle handle);

        // Synchronous readback of a CopySrc-capable 2D or 2D array texture (layers tightly packed).
        bool ReadbackTexture(TextureHandle handle, std::vector<uint8_t>& outBytes);

        // Diagnostic frame capture helpers for verifying rendered swapchain output.
        void ArmFrameCapture();
        bool ReadCapturedFrame(std::vector<uint8_t>& outRgba, uint32_t& outWidth, uint32_t& outHeight);

        struct RenderGraphStats
        {
            uint32_t lastScopeCount = 0;
            uint32_t lastBarrierCount = 0;
            uint64_t lastTransientBytes = 0;
            uint64_t peakTransientBytes = 0;
            uint64_t fallbackCount = 0;
            uint32_t transientStoragePerSlot = 0;
            uint32_t persistentStorageCapacity = 0;
            uint32_t persistentStorageUsed = 0;
            uint64_t transientImageAllocations = 0;
        };

        // Texture resource instrumentation snapshot.
        [[nodiscard]] TextureResourceStats GetTextureResourceStats() const noexcept;
        [[nodiscard]] RenderGraphStats GetRenderGraphStats() const noexcept;
        [[nodiscard]] bool SupportsSceneDepthSampling() const noexcept;
        [[nodiscard]] bool SupportsStorageImages() const noexcept;
        [[nodiscard]] bool SupportsMeshShaders() const noexcept;

        // Pipelines

        // PSO compilation is async on RenderThread. Poll IsReady() before use.
        // Vulkan reserves set 0 for bindless textures and samplers. Pipeline descriptor
        // bindings declare set 1 for both graphics and compute.
        [[nodiscard]] PipelineHandle CreateGraphicsPipeline(const GraphicsPipelineDesc& desc);
        [[nodiscard]] PipelineHandle CreateComputePipeline(const ComputePipelineDesc& desc);

        void DestroyPipeline(PipelineHandle handle);

        // Query 

        // Returns true if the resource has been materialised on the GPU.
        [[nodiscard]] bool IsReady(BufferHandle   handle) const noexcept;
        [[nodiscard]] bool IsReady(TextureHandle  handle) const noexcept;
        [[nodiscard]] bool IsReady(PipelineHandle handle) const noexcept;

        // Number of UpdateTexture calls successfully staged for this generation.
        // Includes partial updates. This is not a GPU completion fence.
        [[nodiscard]] uint64_t GetStagedTextureUpdateCount(TextureHandle handle) const noexcept;

        // Set 0 uses binding 0 for Texture2D, 1 for Texture2DArray and 2 for SamplerId.
        // Returns zero for unavailable slots. Only sample a nonzero index while IsReady(handle)
        // and after the first upload has been submitted. Creation alone does not initialize pixels.
        [[nodiscard]] uint32_t GetTextureBindlessIndex(TextureHandle handle) const noexcept;

        // Returns resolved mip count for a live texture handle (0 if invalid or destroyed).
        [[nodiscard]] uint32_t GetTextureMipCount(TextureHandle handle) const noexcept;

        // Returns set 0 binding 3 descriptor index for a storage texture mip level, or UINT32_MAX if unavailable.
        [[nodiscard]] uint32_t GetStorageBindlessIndex(TextureHandle handle, uint32_t mipLevel = 0) const noexcept;

        [[nodiscard]] uint64_t GetBufferDeviceAddress(BufferHandle handle) const noexcept;

        // Lock-free host copy from a persistently mapped GPUtoCPU buffer.
        [[nodiscard]] bool ReadMappedBuffer(BufferHandle handle, void* outData, uint64_t byteSize, uint64_t offset = 0) const noexcept;

        // Lock-free host copy into a persistently mapped coherent CPUtoGPU buffer.
        [[nodiscard]] bool WriteMappedBuffer(BufferHandle handle, const void* data, uint64_t byteSize, uint64_t offset = 0) const noexcept;

        // Allocates a GPU-epoch-gated slice from Zero's persistently mapped HOST_COHERENT frame ring arena.
        // Returns a synchronous device address valid until the GPU finishes the associated FrameData.
        [[nodiscard]] FrameAllocation AllocateFrameBuffer(FrameData& frame, uint64_t byteSize, uint64_t alignment = 0) const noexcept;
        [[nodiscard]] FrameAllocation UploadFrameBuffer(FrameData& frame, const void* data, uint64_t byteSize, uint64_t alignment = 0) const noexcept;

        [[nodiscard]] RHI::FrameTimingStats GetFrameTimings() const;
        void SetGpuProfilerEnabled(bool enabled);
        [[nodiscard]] bool IsGpuProfilerEnabled() const noexcept;
        void ToggleGpuProfilePipelineExpanded(uint32_t pipelineId);
        [[nodiscard]] uint64_t GetLastSubmittedEpoch() const noexcept;
        [[nodiscard]] uint64_t GetCompletedGpuEpoch() const noexcept;

    private:
        RenderInterface() = default;
        ~RenderInterface() = default;
        RenderInterface(const RenderInterface&) = delete;
        RenderInterface& operator=(const RenderInterface&) = delete;
    };
}
