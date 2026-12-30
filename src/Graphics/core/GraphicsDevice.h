#pragma once
#include <memory>
#include <Engine/Graphics/RHITypes.h>
#include <Engine/Graphics/RenderInterface.h>

namespace Zero
{
    class Buffer;
    class Texture;
    class Pipeline; 
    class GraphicsPipeline;
    class ComputePipeline;

    class BufferDesc;
    struct GraphicsPipelineDesc;
    struct ComputePipelineDesc;
    struct ImageDesc;
    struct TextureUpdate;
    struct FrameAllocation;
    struct FrameData;

    class GraphicsDevice
    {
    public:
        virtual ~GraphicsDevice() = default;

        virtual GraphicsPipeline* CreateGraphicsPipeline(const GraphicsPipelineDesc& desc) = 0;
        virtual void DestroyGraphicsPipeline(GraphicsPipeline* pipeline) = 0;

        virtual ComputePipeline* CreateComputePipeline(const ComputePipelineDesc& desc) = 0;
        virtual void DestroyComputePipeline(ComputePipeline* pipeline) = 0;

        virtual uint32_t GetBindlessCapacity() const { return 0; }
        virtual bool SupportsSceneDepthSampling() const noexcept { return false; }
        virtual bool SupportsStorageImages() const noexcept { return false; }
        virtual bool SupportsMeshShaders() const noexcept { return false; }
        virtual void RegisterBindlessTexture(uint32_t, Texture*) {}
        virtual void UnregisterBindlessTexture(uint32_t, Texture*) {}
        [[nodiscard]] virtual uint32_t GetStorageBindlessIndex(Texture*, uint32_t = 0) const noexcept { return UINT32_MAX; }
        virtual Texture* CreateTexture(const ImageDesc& desc) = 0;
        virtual void DestroyTexture(Texture* texture) = 0;
        virtual bool UpdateTexture(Texture* dst, const TextureUpdate& update) = 0;
        virtual bool ReadbackTexture(Texture* src, std::vector<uint8_t>& outBytes) = 0;

        [[nodiscard]] virtual uint64_t GetLastSubmittedEpoch() const noexcept { return 0; }
        [[nodiscard]] virtual uint64_t GetCompletedGpuEpoch() const noexcept { return 0; }

        virtual void ArmFrameCapture() {}
        virtual bool ReadCapturedFrame(std::vector<uint8_t>& outRgba, uint32_t& outWidth, uint32_t& outHeight) { return false; }

        // Frame lifecycle
        virtual bool BeginFrame() = 0;

        // Executes all queued buffer updates via staging and issues memory barriers.
        // Must be called before RenderFrame.
        virtual void FlushTransfers() = 0;

        // Flushes CPU caches for non-coherent memory domains (CPUtoGPU)
        //virtual void FlushMappedMemory(Buffer* buffer, size_t offsetBytes, size_t sizeBytes) = 0;

        virtual void RenderFrame(class FrameData* frame) = 0;

#ifdef ZERO_ENABLE_IMGUI_TOOLS
        virtual void InitImGui() = 0;
        virtual void ShutdownImGui() = 0;
        virtual void UpdateImGuiTextures() = 0;
#endif

        virtual void init() = 0;
        virtual void SwapBuffers() = 0;

        virtual Buffer* CreateBuffer(const BufferDesc& desc) = 0;
        virtual void DestroyBuffer(Buffer* buffer) = 0;
        virtual void UpdateBuffer(Buffer* dst, size_t dstOffset, const void* data, size_t sizeBytes) = 0;

        // Queues a copy operation. Does NOT block.
        // If dst is CPU-visible, memcpy directly.
        // If dst is GPU-only, memcpy to internal staging buffer and record copy command.
        virtual void CopyBuffer(Buffer* src, size_t srcOffset, Buffer* dst, size_t dstOffset, size_t sizeBytes) = 0;

        [[nodiscard]] virtual FrameAllocation AllocateFrameBuffer(FrameData&, uint64_t, uint64_t = 0) noexcept { return {}; }
        virtual void CommitFrameAllocations(FrameData*, bool) noexcept {}

        virtual void OnFinished() = 0;

        virtual void OnRenderSurfaceResize() = 0;

        virtual RHI::FrameTimingStats GetLastFrameTimings() const { return {}; }
        virtual void SetGpuProfilerEnabled(bool) {}
        [[nodiscard]] virtual bool IsGpuProfilerEnabled() const noexcept { return false; }
        virtual void ToggleGpuProfilePipelineExpanded(uint32_t) {}
    };

}
