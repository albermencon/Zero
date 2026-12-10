#pragma once
#include <Engine/Core.h>
#include <Engine/UI/UITypes.h>
#include <Engine/UI/UIFrame.h>
#include <Engine/UI/UIBuilder.h>
#include <cstdint>
#include <memory>
#include <string_view>

namespace Zero
{
    class Event;

    struct ZERO_API UIConfig
    {
        int32_t maxElements = 8192;
        int32_t maxMeasureTextCacheWords = 16384;
        size_t arenaBytesOverride = 0; // 0 = auto from Clay_MinMemorySize()
        uint32_t atlasPageWidth = 512;
        uint32_t atlasPageHeight = 512;
        uint64_t maxAtlasBytes = 16ull * 1024 * 1024;
    };

    struct ZERO_API UIFontStats
    {
        uint32_t atlasPageCount = 0;
        uint64_t atlasMemoryBytes = 0;
        uint64_t glyphCacheHits = 0;
        uint64_t glyphCacheMisses = 0;
        uint32_t atlasEvictions = 0;
        uint32_t atlasExhaustions = 0;
    };

    enum class ZERO_API UIErrorType : uint8_t
    {
        TextMeasurementNotProvided = 0,
        ArenaCapacityExceeded,
        ElementsCapacityExceeded,
        TextMeasurementCapacityExceeded,
        DuplicateId,
        FloatingParentNotFound,
        PercentageOverOne,
        InternalError
    };

    struct ZERO_API UIErrorInfo
    {
        UIErrorType type = UIErrorType::InternalError;
        std::string_view message{};
    };

    using UIErrorCallback = void (*)(const UIErrorInfo& err, void* userData);

    class ZERO_API UIContext
    {
    public:
        explicit UIContext(const UIConfig& config = {});
        ~UIContext();

        UIContext(const UIContext&) = delete;
        UIContext& operator=(const UIContext&) = delete;
        UIContext(UIContext&&) noexcept;
        UIContext& operator=(UIContext&&) noexcept;

        void SetErrorCallback(UIErrorCallback cb, void* userData = nullptr);

        void SetViewport(uint32_t windowWidth, uint32_t windowHeight,
                         uint32_t framebufferWidth, uint32_t framebufferHeight,
                         float monitorScale = 1.0f, float userScale = 1.0f,
                         uint64_t surfaceRevision = 0);

        void SetPointerState(float windowX, float windowY, bool pointerDown);
        void UpdateScroll(float deltaX, float deltaY, float deltaTime);

        bool HandleEvent(Event& event, bool toolWantsMouse = false, bool toolWantsKeyboard = false);
        void NotifyToolCapture(bool toolWantsMouse, bool toolWantsKeyboard);
        void OnFocusLost();
        void OnLayoutInvalidated();
        void RequestFocus(UIElementId id) noexcept;
        void SyncGameplayInputState(bool toolWantsMouse = false, bool toolWantsKeyboard = false) const;

        [[nodiscard]] UIElementId GetHoveredId() const noexcept;
        [[nodiscard]] UIElementId GetFocusedId() const noexcept;
        [[nodiscard]] UIElementId GetPressedId() const noexcept;
        [[nodiscard]] UIElementId GetActiveModalId() const noexcept;
        [[nodiscard]] bool WantsMouse() const noexcept;
        [[nodiscard]] bool WantsKeyboard() const noexcept;

        UIBuilder& BeginLayout();
        void EndLayout(UIFrame& outFrame);

        [[nodiscard]] float GetLayoutWidth() const noexcept;
        [[nodiscard]] float GetLayoutHeight() const noexcept;
        [[nodiscard]] uint32_t GetFramebufferWidth() const noexcept;
        [[nodiscard]] uint32_t GetFramebufferHeight() const noexcept;
        [[nodiscard]] uint64_t GetSurfaceRevision() const noexcept;
        [[nodiscard]] uint64_t GetLayoutGeneration() const noexcept;
        [[nodiscard]] uint64_t GetErrorCount() const noexcept;
        [[nodiscard]] uint64_t GetLayoutFailureCount() const noexcept;
        [[nodiscard]] UIErrorInfo GetLastError() const noexcept;
        [[nodiscard]] UIFontStats GetFontStats() const noexcept;

        [[nodiscard]] UIFontId LoadFontFromMemory(const void* data, size_t sizeBytes, std::string_view debugName = {});
        [[nodiscard]] UIFontId LoadFontFromFile(std::string_view path);
        bool AddFallbackFont(UIFontId primary, UIFontId fallback);
        void PrewarmDefaultFont(uint16_t fontSize = 16);
        [[nodiscard]] UIVec2 WindowToLayout(float windowX, float windowY) const noexcept;
        [[nodiscard]] UIVec2 LayoutToWindow(float layoutX, float layoutY) const noexcept;
        [[nodiscard]] const std::vector<UIHitRegion>& GetHitRegions() const noexcept;
        [[nodiscard]] UIImageId RegisterTexture(TextureHandle texture, uint32_t width = 0, uint32_t height = 0);
        void UnregisterTexture(UIImageId image);

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
