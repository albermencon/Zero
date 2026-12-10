#pragma once
#include <memory>
#include <string>
#include <functional>
#include "Engine/Application.h"
#include "Event.h"
#include <atomic>

namespace Zero
{
    enum class PresentModePolicy
    {
        VSync = 0,    // FIFO (capped, no tearing, power efficient)
        Immediate,    // Immediate (uncapped, tearing, lowest latency)
        Mailbox       // Mailbox (uncapped, no tearing, triple-buffered)
    };

    enum class BackendType
    {
        Vulkan = 0,
        D3D12,
        OpenGL,
        Metal, // fuck it
        COUNT
    };

    struct WindowProps
    {
        std::string Title;
        BackendType backend;
        uint32_t Width;
        uint32_t Height;
        bool Fullscreen;
        bool VSync;
        bool Resizable;
        bool Visible;

        WindowProps(const std::string& title = "Voxel Engine",
            BackendType bd = BackendType::Vulkan,
            uint32_t width = 1280,
            uint32_t height = 720,
            bool fullscreen = false,
            bool vsync = true,
            bool resizable = true,
            bool visible = true)
            : Title(title), backend(bd), Width(width), Height(height),
            Fullscreen(fullscreen), VSync(vsync),
            Resizable(resizable), Visible(visible) {
        }
    };

    // Forward declare platform-specific window implementation
    class WindowImpl;
    class Application;

    class ZERO_API Window
    {
    public:
        using EventCallbackFn = std::function<void(Event&)>;

        Window(const WindowProps& props = WindowProps());
        ~Window();

        // No copying allowed
        Window(const Window&) = delete;
        Window& operator=(const Window&) = delete;

        // Allow moving
        Window(Window&& other) noexcept;
        Window& operator=(Window&& other) noexcept;

        // Core functionality
        void SetPresentModePolicy(PresentModePolicy policy);
        PresentModePolicy GetPresentModePolicy() const;

        void SetVSync(bool enabled) { SetPresentModePolicy(enabled ? PresentModePolicy::VSync : PresentModePolicy::Immediate); }
        bool IsVSync() const { return GetPresentModePolicy() == PresentModePolicy::VSync; }

        // Window properties
        uint32_t GetWindowWidth() const;
        uint32_t GetWindowHeight() const;
        std::pair<uint32_t, uint32_t> GetWindowSize() const;

        void SetWindowWidth(uint32_t width);
        void SetWindowHeight(uint32_t height);
        void SetWindowSize(uint32_t width, uint32_t height);

        // Frame Buffer properties
        uint32_t GetFrameBufferWidth() const;
        uint32_t GetFrameBufferHeight() const;
        std::pair<uint32_t, uint32_t> GetFrameBufferSize() const;
        float GetContentScale() const;

        // Window state
        void SetTitle(const std::string& title);
        const std::string& GetTitle() const;

        void SetFullscreen(bool fullscreen);
        bool IsFullscreen() const;

        void SetVisible(bool visible);
        bool IsVisible() const;

        void SetCursorCaptured(bool captured);
        bool IsCursorCaptured() const;

        void* GetNativeWindow() const;

        // Platform info
        static std::string GetPlatformName();

    private:
        friend Application;
        void PollEvents();
        void SetEventCallback(const EventCallbackFn& callback);

        std::unique_ptr<WindowImpl> m_Impl;
        std::atomic<PresentModePolicy> m_PresentModePolicy{ PresentModePolicy::VSync };
    };
}
