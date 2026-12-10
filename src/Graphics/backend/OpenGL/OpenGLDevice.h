#pragma once
#include "Graphics/core/GraphicsDevice.h"
#include "Graphics/core/GraphicsCore.h"
#include "Engine/Window.h"
#include <glad/glad.h>

namespace Zero
{
    class Window;

    class OpenGLDevice : public GraphicsDevice
    {
    public:
        OpenGLDevice(Window* window);
        virtual ~OpenGLDevice() override;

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

        virtual Buffer* CreateBuffer(const BufferDesc& desc) override;
        virtual void DestroyBuffer(Buffer* buffer) override;
        virtual void UpdateBuffer(Buffer* dst, size_t dstOffset, const void* data, size_t sizeBytes) override;
        virtual void CopyBuffer(Buffer* src, size_t srcOffset, Buffer* dst, size_t dstOffset, size_t sizeBytes) override;

        virtual void FlushTransfers() override;

        virtual void OnRenderSurfaceResize() override;

        virtual GraphicsPipeline* CreateGraphicsPipeline(const GraphicsPipelineDesc& desc) override;
        virtual void DestroyGraphicsPipeline(GraphicsPipeline* pipeline) override {}

        virtual ComputePipeline* CreateComputePipeline(const ComputePipelineDesc& desc) override;
        virtual void DestroyComputePipeline(ComputePipeline* pipeline) override {}

        virtual Texture* CreateTexture(const ImageDesc& desc) override;
        virtual void DestroyTexture(Texture* texture) override;
        virtual bool UpdateTexture(Texture* dst, const TextureUpdate& update) override;
        virtual bool ReadbackTexture(Texture* src, std::vector<uint8_t>& outBytes) override;
    private:
        Window* m_window = nullptr;
        bool m_SwapChainDirty = false;
        unsigned int m_shaderProgram = 0;
        unsigned int m_vao = 0;
        bool m_contextMadeCurrentOnRenderThread = false;
        PresentModePolicy m_currentPolicy = PresentModePolicy::VSync;
        bool m_policyInitialized = false;

        uint32_t m_currentFrame = 0;
        GLsync m_frameFences[MAX_FRAMES_IN_FLIGHT]{ nullptr };
    };
}
