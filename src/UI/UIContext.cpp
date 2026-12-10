#include "pch.h"
#include "UI/ClayBackend.h"
#include "UI/UIGeometryEncoder.h"
#include "UI/UIFontSystem.h"
#include "UI/UIInputRouter.h"
#include <Engine/UI/UIContext.h>
#include <Engine/Event.h>
#include <Engine/ApplicationEvent.h>
#include <Engine/KeyEvent.h>
#include <Engine/MouseEvent.h>
#include <Engine/Log.h>

extern "C" bool Zero_ClayHasCapacityWarning(const Clay_Context* ctx);
#include <algorithm>
#include <cstdlib>
#include <string>

#ifdef _WIN32
#include <malloc.h>
#endif

namespace Zero
{
    namespace
    {
        [[nodiscard]] UIErrorType ToUIErrorType(Clay_ErrorType type) noexcept
        {
            switch (type)
            {
            case CLAY_ERROR_TYPE_TEXT_MEASUREMENT_FUNCTION_NOT_PROVIDED: return UIErrorType::TextMeasurementNotProvided;
            case CLAY_ERROR_TYPE_ARENA_CAPACITY_EXCEEDED:               return UIErrorType::ArenaCapacityExceeded;
            case CLAY_ERROR_TYPE_ELEMENTS_CAPACITY_EXCEEDED:            return UIErrorType::ElementsCapacityExceeded;
            case CLAY_ERROR_TYPE_TEXT_MEASUREMENT_CAPACITY_EXCEEDED:    return UIErrorType::TextMeasurementCapacityExceeded;
            case CLAY_ERROR_TYPE_DUPLICATE_ID:                          return UIErrorType::DuplicateId;
            case CLAY_ERROR_TYPE_FLOATING_CONTAINER_PARENT_NOT_FOUND:   return UIErrorType::FloatingParentNotFound;
            case CLAY_ERROR_TYPE_PERCENTAGE_OVER_1:                     return UIErrorType::PercentageOverOne;
            case CLAY_ERROR_TYPE_INTERNAL_ERROR:
            default:                                                    return UIErrorType::InternalError;
            }
        }

        void* AllocAligned(size_t alignment, size_t size)
        {
#ifdef _WIN32
            return _aligned_malloc(size, alignment);
#else
            const size_t rounded = ((size + alignment - 1) / alignment) * alignment;
            return std::aligned_alloc(alignment, rounded);
#endif
        }

        void FreeAligned(void* ptr)
        {
#ifdef _WIN32
            _aligned_free(ptr);
#else
            std::free(ptr);
#endif
        }
    }

    struct UIContext::Impl
    {
        UIConfig config{};
        void* arenaMemory = nullptr;
        size_t arenaCapacity = 0;
        Clay_Context* clayContext = nullptr;

        UIBuilderImpl builderImpl;
        UIBuilder builder{ &builderImpl };
        UIGeometryEncoder encoder;
        UIFontSystem fontSystem;
        UIInputRouter inputRouter;
        uint64_t seenFontRevision = 0;
        bool frameHasFatalLayoutError = false;
        uint64_t layoutFailureCount = 0;

        uint32_t windowWidth = 0;
        uint32_t windowHeight = 0;
        uint32_t framebufferWidth = 0;
        uint32_t framebufferHeight = 0;
        float monitorScale = 1.0f;
        float userScale = 1.0f;
        float layoutWidth = 0.0f;
        float layoutHeight = 0.0f;
        uint64_t surfaceRevision = 0;
        uint64_t layoutGeneration = 0;

        float lastPointerWindowX = 0.0f;
        float lastPointerWindowY = 0.0f;
        bool lastPointerDown = false;
        Clay_Vector2 pendingScrollDelta{ 0.0f, 0.0f };
        float pendingScrollDt = 1.0f / 60.0f;

        UIErrorCallback errorCallback = nullptr;
        void* errorUserData = nullptr;
        uint64_t errorCount = 0;
        UIErrorType lastErrorType = UIErrorType::InternalError;
        std::string lastErrorMessage;

        std::unordered_map<uint32_t, UIImageRecord> registeredImages;
        uint32_t nextImageId = 1;
        std::vector<UIHitRegion> completedHitRegions;

        static Clay_Dimensions MeasureTextCallback(Clay_StringSlice text, Clay_TextElementConfig* config, void* userData)
        {
            auto* self = static_cast<Impl*>(userData);
            if (!self || !text.chars || text.length <= 0)
                return Clay_Dimensions{ 0.0f, config && config->fontSize > 0 ? static_cast<float>(config->fontSize) : 16.0f };

            UITextStyle style{};
            if (config)
            {
                style.fontId = UIFontId{ config->fontId };
                style.fontSize = config->fontSize > 0 ? config->fontSize : 16;
                style.letterSpacing = config->letterSpacing;
                style.lineHeight = config->lineHeight;
            }

            UIGlyphRun run;
            self->fontSystem.BuildGlyphRun(
                std::string_view(text.chars, static_cast<size_t>(text.length)),
                style,
                false,
                run
            );
            return Clay_Dimensions{ run.totalWidth, run.lineHeight > 0.0f ? run.lineHeight : static_cast<float>(style.fontSize) };
        }

        static void HandleClayError(Clay_ErrorData err)
        {
            auto* self = static_cast<Impl*>(err.userData);
            if (!self)
                return;

            ++self->errorCount;
            self->lastErrorType = ToUIErrorType(err.errorType);
            if (self->lastErrorType == UIErrorType::ArenaCapacityExceeded ||
                self->lastErrorType == UIErrorType::ElementsCapacityExceeded ||
                self->lastErrorType == UIErrorType::TextMeasurementCapacityExceeded)
            {
                self->frameHasFatalLayoutError = true;
            }
            if (err.errorText.chars && err.errorText.length > 0)
                self->lastErrorMessage.assign(err.errorText.chars, static_cast<size_t>(err.errorText.length));
            else
                self->lastErrorMessage.clear();

            ZERO_CORE_ERROR("Clay UI error ({0}): {1}", static_cast<int>(self->lastErrorType), self->lastErrorMessage);

            if (self->errorCallback)
            {
                self->errorCallback(UIErrorInfo{ self->lastErrorType, self->lastErrorMessage }, self->errorUserData);
            }
        }

        void ActivateClayContext() const noexcept
        {
            Clay_SetCurrentContext(clayContext);
        }

        explicit Impl(const UIConfig& cfg)
            : config(cfg)
            , fontSystem(cfg.atlasPageWidth, cfg.atlasPageHeight, cfg.maxAtlasBytes)
        {
            builderImpl.images = &registeredImages;

            // Reset current context before configuring defaults so Clay_MinMemorySize reflects limits.
            Clay_Context* previous = Clay_GetCurrentContext();
            Clay_SetCurrentContext(nullptr);

            if (config.maxElements > 0)
                Clay_SetMaxElementCount(config.maxElements);
            if (config.maxMeasureTextCacheWords > 0)
                Clay_SetMaxMeasureTextCacheWordCount(config.maxMeasureTextCacheWords);

            const uint32_t minBytes = Clay_MinMemorySize();
            arenaCapacity = config.arenaBytesOverride > 0 ? config.arenaBytesOverride : static_cast<size_t>(minBytes);
            arenaMemory = AllocAligned(64, arenaCapacity);
            ZERO_CORE_ASSERT(arenaMemory, "Failed to allocate aligned Clay arena");

            Clay_Arena arena = Clay_CreateArenaWithCapacityAndMemory(arenaCapacity, arenaMemory);
            Clay_ErrorHandler errorHandler{ &Impl::HandleClayError, this };
            clayContext = Clay_Initialize(arena, Clay_Dimensions{ 0.0f, 0.0f }, errorHandler);
            ActivateClayContext();
            Clay_SetMeasureTextFunction(&Impl::MeasureTextCallback, this);
            seenFontRevision = fontSystem.GetFontStateRevision();

            if (previous && previous != clayContext)
                Clay_SetCurrentContext(previous);
        }

        ~Impl()
        {
            if (Clay_GetCurrentContext() == clayContext)
                Clay_SetCurrentContext(nullptr);

            clayContext = nullptr;
            if (arenaMemory)
            {
                FreeAligned(arenaMemory);
                arenaMemory = nullptr;
            }
            arenaCapacity = 0;
        }
    };

    UIContext::UIContext(const UIConfig& config)
        : m_impl(std::make_unique<Impl>(config))
    {
    }

    UIContext::~UIContext() = default;
    UIContext::UIContext(UIContext&&) noexcept = default;
    UIContext& UIContext::operator=(UIContext&&) noexcept = default;

    void UIContext::SetErrorCallback(UIErrorCallback cb, void* userData)
    {
        if (!m_impl)
            return;
        m_impl->errorCallback = cb;
        m_impl->errorUserData = userData;
    }

    void UIContext::SetViewport(uint32_t windowWidth, uint32_t windowHeight,
                                uint32_t framebufferWidth, uint32_t framebufferHeight,
                                float monitorScale, float userScale,
                                uint64_t surfaceRevision)
    {
        if (!m_impl)
            return;

        m_impl->windowWidth = windowWidth;
        m_impl->windowHeight = windowHeight;
        m_impl->framebufferWidth = framebufferWidth;
        m_impl->framebufferHeight = framebufferHeight;
        m_impl->monitorScale = monitorScale > 0.0f ? monitorScale : 1.0f;
        m_impl->userScale = userScale > 0.0f ? userScale : 1.0f;
        const bool surfaceChanged = (surfaceRevision != 0 && surfaceRevision != m_impl->surfaceRevision);
        m_impl->surfaceRevision = surfaceRevision;

        const float effectiveScale = std::max(0.25f, m_impl->monitorScale * m_impl->userScale);
        m_impl->fontSystem.SetRasterScale(effectiveScale);
        const float newWidth = (framebufferWidth > 0 && framebufferHeight > 0)
            ? static_cast<float>(framebufferWidth) / effectiveScale
            : 0.0f;
        const float newHeight = (framebufferWidth > 0 && framebufferHeight > 0)
            ? static_cast<float>(framebufferHeight) / effectiveScale
            : 0.0f;

        if (surfaceChanged || newWidth != m_impl->layoutWidth || newHeight != m_impl->layoutHeight)
            m_impl->inputRouter.OnLayoutInvalidated();

        m_impl->layoutWidth = newWidth;
        m_impl->layoutHeight = newHeight;

        m_impl->builderImpl.layoutWidth = m_impl->layoutWidth;
        m_impl->builderImpl.layoutHeight = m_impl->layoutHeight;
    }

    UIVec2 UIContext::WindowToLayout(float windowX, float windowY) const noexcept
    {
        if (!m_impl || m_impl->windowWidth == 0 || m_impl->windowHeight == 0 ||
            m_impl->layoutWidth <= 0.0f || m_impl->layoutHeight <= 0.0f)
        {
            return {};
        }

        const float sx = m_impl->layoutWidth / static_cast<float>(m_impl->windowWidth);
        const float sy = m_impl->layoutHeight / static_cast<float>(m_impl->windowHeight);
        return { windowX * sx, windowY * sy };
    }

    UIVec2 UIContext::LayoutToWindow(float layoutX, float layoutY) const noexcept
    {
        if (!m_impl || m_impl->windowWidth == 0 || m_impl->windowHeight == 0 ||
            m_impl->layoutWidth <= 0.0f || m_impl->layoutHeight <= 0.0f)
        {
            return {};
        }

        const float sx = static_cast<float>(m_impl->windowWidth) / m_impl->layoutWidth;
        const float sy = static_cast<float>(m_impl->windowHeight) / m_impl->layoutHeight;
        return { layoutX * sx, layoutY * sy };
    }

    void UIContext::SetPointerState(float windowX, float windowY, bool pointerDown)
    {
        if (!m_impl)
            return;

        const bool prevDown = m_impl->lastPointerDown;
        m_impl->lastPointerWindowX = windowX;
        m_impl->lastPointerWindowY = windowY;
        m_impl->lastPointerDown = pointerDown;

        m_impl->ActivateClayContext();
        const UIVec2 lp = WindowToLayout(windowX, windowY);
        Clay_SetPointerState(Clay_Vector2{ lp.x, lp.y }, pointerDown);

        m_impl->inputRouter.SetPointerPosition(windowX, windowY, lp, m_impl->completedHitRegions, false);
        if (pointerDown != prevDown)
            m_impl->inputRouter.OnMouseButton(0, pointerDown, m_impl->completedHitRegions, false);
    }

    void UIContext::UpdateScroll(float deltaX, float deltaY, float deltaTime)
    {
        if (!m_impl)
            return;
        m_impl->pendingScrollDelta.x += deltaX;
        m_impl->pendingScrollDelta.y += deltaY;
        if (deltaTime > 0.0f)
            m_impl->pendingScrollDt = deltaTime;
    }

    bool UIContext::HandleEvent(Event& event, bool toolWantsMouse, bool toolWantsKeyboard)
    {
        if (!m_impl)
            return false;

        switch (event.GetEventType())
        {
        case EventType::WindowLostFocus:
            OnFocusLost();
            return false;

        case EventType::WindowResize:
        case EventType::RenderSurfaceResize:
            OnLayoutInvalidated();
            return false;

        case EventType::MouseMoved:
        {
            auto& move = static_cast<MouseMovedEvent&>(event);
            m_impl->lastPointerWindowX = move.GetX();
            m_impl->lastPointerWindowY = move.GetY();
            m_impl->ActivateClayContext();
            const UIVec2 lp = WindowToLayout(move.GetX(), move.GetY());
            Clay_SetPointerState(Clay_Vector2{ lp.x, lp.y }, m_impl->lastPointerDown);
            m_impl->inputRouter.SetPointerPosition(move.GetX(), move.GetY(), lp,
                                                   m_impl->completedHitRegions, toolWantsMouse);
            if (!toolWantsMouse && (m_impl->inputRouter.GetActiveModalId().IsValid() ||
                                    m_impl->inputRouter.GetPressedId().IsValid()))
            {
                event.Handled = true;
                return true;
            }
            return false;
        }

        case EventType::MouseButtonPressed:
        case EventType::MouseButtonReleased:
        {
            const bool pressed = (event.GetEventType() == EventType::MouseButtonPressed);
            const int button = static_cast<const MouseButtonEvent&>(event).GetMouseButton();
            if (button == 0)
            {
                m_impl->lastPointerDown = pressed;
                m_impl->ActivateClayContext();
                const UIVec2 lp = WindowToLayout(m_impl->lastPointerWindowX, m_impl->lastPointerWindowY);
                Clay_SetPointerState(Clay_Vector2{ lp.x, lp.y }, pressed);
            }
            const bool handled = m_impl->inputRouter.OnMouseButton(
                button, pressed, m_impl->completedHitRegions, toolWantsMouse);
            if (handled)
                event.Handled = true;
            return handled;
        }

        case EventType::MouseScrolled:
        {
            const auto& scroll = static_cast<const MouseScrolledEvent&>(event);
            struct ScrollCtx
            {
                Impl* impl;
            } scrollCtx{ m_impl.get() };

            auto applyScroll = [](void* raw, float dx, float dy) {
                auto* sc = static_cast<ScrollCtx*>(raw)->impl;
                sc->pendingScrollDelta.x += dx * 3.0f;
                sc->pendingScrollDelta.y += dy * 3.0f;
            };

            const bool handled = m_impl->inputRouter.OnMouseScroll(
                scroll.GetXOffset(), scroll.GetYOffset(), m_impl->completedHitRegions,
                toolWantsMouse, applyScroll, &scrollCtx);
            if (handled)
                event.Handled = true;
            return handled;
        }

        case EventType::KeyPressed:
        {
            const auto& keyEvt = static_cast<const KeyPressedEvent&>(event);
            const bool handled = m_impl->inputRouter.OnKey(
                keyEvt.GetKeyCode(), true, keyEvt.IsRepeat(),
                m_impl->completedHitRegions, toolWantsKeyboard);
            if (handled)
                event.Handled = true;
            return handled;
        }

        case EventType::KeyReleased:
        {
            const auto& keyEvt = static_cast<const KeyReleasedEvent&>(event);
            const bool handled = m_impl->inputRouter.OnKey(
                keyEvt.GetKeyCode(), false, false,
                m_impl->completedHitRegions, toolWantsKeyboard);
            if (handled)
                event.Handled = true;
            return handled;
        }

        default:
            return false;
        }
    }

    void UIContext::NotifyToolCapture(bool toolWantsMouse, bool toolWantsKeyboard)
    {
        if (m_impl)
            m_impl->inputRouter.NotifyToolCapture(toolWantsMouse, toolWantsKeyboard, m_impl->completedHitRegions);
    }

    void UIContext::OnFocusLost()
    {
        if (!m_impl)
            return;
        m_impl->lastPointerDown = false;
        m_impl->inputRouter.OnFocusLost();
    }

    void UIContext::OnLayoutInvalidated()
    {
        if (m_impl)
            m_impl->inputRouter.OnLayoutInvalidated();
    }

    void UIContext::RequestFocus(UIElementId id) noexcept
    {
        if (m_impl)
            m_impl->inputRouter.RequestFocus(id, m_impl->completedHitRegions);
    }

    void UIContext::SyncGameplayInputState(bool toolWantsMouse, bool toolWantsKeyboard) const
    {
        if (m_impl)
            m_impl->inputRouter.NotifyToolCapture(toolWantsMouse, toolWantsKeyboard, m_impl->completedHitRegions);
    }

    UIElementId UIContext::GetHoveredId() const noexcept { return m_impl ? m_impl->inputRouter.GetHoveredId() : UIElementId{}; }
    UIElementId UIContext::GetFocusedId() const noexcept { return m_impl ? m_impl->inputRouter.GetFocusedId() : UIElementId{}; }
    UIElementId UIContext::GetPressedId() const noexcept { return m_impl ? m_impl->inputRouter.GetPressedId() : UIElementId{}; }
    UIElementId UIContext::GetActiveModalId() const noexcept { return m_impl ? m_impl->inputRouter.GetActiveModalId() : UIElementId{}; }
    bool UIContext::WantsMouse() const noexcept { return m_impl && m_impl->inputRouter.WantsMouse(); }
    bool UIContext::WantsKeyboard() const noexcept { return m_impl && m_impl->inputRouter.WantsKeyboard(); }

    UIBuilder& UIContext::BeginLayout()
    {
        m_impl->ActivateClayContext();
        if (m_impl->layoutGeneration > 0)
        {
            Clay_UpdateScrollContainers(false, m_impl->pendingScrollDelta, m_impl->pendingScrollDt);
        }
        m_impl->pendingScrollDelta = { 0.0f, 0.0f };
        m_impl->pendingScrollDt = 1.0f / 60.0f;

        m_impl->frameHasFatalLayoutError = false;
        m_impl->fontSystem.BeginFrame(m_impl->layoutGeneration + 1);
        m_impl->fontSystem.PrewarmDefaultFont();

        const uint64_t rev = m_impl->fontSystem.GetFontStateRevision();
        if (rev != m_impl->seenFontRevision)
        {
            Clay_ResetMeasureTextCache();
            m_impl->seenFontRevision = rev;
        }

        m_impl->builderImpl.arena.Reset();
        m_impl->builderImpl.screenSeeds.clear();
        m_impl->builderImpl.containerScopeStack.clear();
        m_impl->builderImpl.clipOwnerStack.clear();
        m_impl->builderImpl.pendingHitRegions.clear();
        m_impl->builderImpl.pendingClipOwners.clear();
        m_impl->builderImpl.openContainerDepth = 0;

        m_impl->inputRouter.TransferToBuilder(m_impl->builderImpl);

        Clay_SetLayoutDimensions(Clay_Dimensions{ m_impl->layoutWidth, m_impl->layoutHeight });
        Clay_BeginLayout();
        return m_impl->builder;
    }

    void UIContext::EndLayout(UIFrame& outFrame)
    {
        m_impl->ActivateClayContext();
        while (m_impl->builderImpl.openContainerDepth > 0)
        {
            --m_impl->builderImpl.openContainerDepth;
            Clay__CloseElement();
        }
        const Clay_RenderCommandArray commands = Clay_EndLayout();
        ++m_impl->layoutGeneration;

        if (Zero_ClayHasCapacityWarning(m_impl->clayContext))
        {
            m_impl->frameHasFatalLayoutError = true;
            ++m_impl->errorCount;
            m_impl->lastErrorType = UIErrorType::ElementsCapacityExceeded;
            m_impl->lastErrorMessage = "Clay capacity exceeded";
        }

        if (m_impl->frameHasFatalLayoutError)
        {
            ++m_impl->layoutFailureCount;
            outFrame.Reset();
            m_impl->completedHitRegions.clear();
            m_impl->inputRouter.OnLayoutPublished(m_impl->completedHitRegions);
            m_impl->inputRouter.ClearBuilderTransient(m_impl->builderImpl);
            m_impl->builderImpl.arena.Reset();
            m_impl->builderImpl.screenSeeds.clear();
            m_impl->builderImpl.containerScopeStack.clear();
            m_impl->builderImpl.clipOwnerStack.clear();
            m_impl->builderImpl.pendingHitRegions.clear();
            m_impl->builderImpl.pendingClipOwners.clear();
            return;
        }

        m_impl->encoder.Encode(
            commands,
            m_impl->layoutWidth,
            m_impl->layoutHeight,
            m_impl->framebufferWidth,
            m_impl->framebufferHeight,
            m_impl->surfaceRevision,
            m_impl->layoutGeneration,
            &m_impl->fontSystem,
            outFrame
        );

        // Publish hit regions from completed Clay layout
        m_impl->completedHitRegions.clear();
        m_impl->completedHitRegions.reserve(m_impl->builderImpl.pendingHitRegions.size());
        for (size_t i = 0; i < m_impl->builderImpl.pendingHitRegions.size(); ++i)
        {
            auto region = m_impl->builderImpl.pendingHitRegions[i];
            const Clay_ElementData data = Clay_GetElementData(Clay_ElementId{ region.id.value, 0, 0, {} });
            if (data.found)
            {
                region.bounds = UIRect{
                    data.boundingBox.x,
                    data.boundingBox.y,
                    data.boundingBox.width,
                    data.boundingBox.height
                };
                if (i < m_impl->builderImpl.pendingClipOwners.size() &&
                    m_impl->builderImpl.pendingClipOwners[i].IsValid())
                {
                    const Clay_ElementData clipData = Clay_GetElementData(
                        Clay_ElementId{ m_impl->builderImpl.pendingClipOwners[i].value, 0, 0, {} });
                    if (clipData.found)
                    {
                        region.hasClip = true;
                        region.clipBounds = UIRect{
                            clipData.boundingBox.x,
                            clipData.boundingBox.y,
                            clipData.boundingBox.width,
                            clipData.boundingBox.height
                        };
                    }
                    else
                    {
                        region.hasClip = false;
                    }
                }
                m_impl->completedHitRegions.push_back(region);
            }
        }

        m_impl->inputRouter.OnLayoutPublished(m_impl->completedHitRegions);
        m_impl->inputRouter.ClearBuilderTransient(m_impl->builderImpl);

        // Release temporary build arena immediately so UIFrame ownership is proven self-contained.
        m_impl->builderImpl.arena.Reset();
        m_impl->builderImpl.screenSeeds.clear();
        m_impl->builderImpl.containerScopeStack.clear();
        m_impl->builderImpl.clipOwnerStack.clear();
        m_impl->builderImpl.pendingHitRegions.clear();
        m_impl->builderImpl.pendingClipOwners.clear();
        m_impl->builderImpl.openContainerDepth = 0;
    }

    float UIContext::GetLayoutWidth() const noexcept { return m_impl ? m_impl->layoutWidth : 0.0f; }
    float UIContext::GetLayoutHeight() const noexcept { return m_impl ? m_impl->layoutHeight : 0.0f; }
    uint32_t UIContext::GetFramebufferWidth() const noexcept { return m_impl ? m_impl->framebufferWidth : 0; }
    uint32_t UIContext::GetFramebufferHeight() const noexcept { return m_impl ? m_impl->framebufferHeight : 0; }
    uint64_t UIContext::GetSurfaceRevision() const noexcept { return m_impl ? m_impl->surfaceRevision : 0; }
    uint64_t UIContext::GetLayoutGeneration() const noexcept { return m_impl ? m_impl->layoutGeneration : 0; }
    uint64_t UIContext::GetErrorCount() const noexcept { return m_impl ? m_impl->errorCount : 0; }
    uint64_t UIContext::GetLayoutFailureCount() const noexcept { return m_impl ? m_impl->layoutFailureCount : 0; }

    UIErrorInfo UIContext::GetLastError() const noexcept
    {
        if (!m_impl)
            return {};
        return UIErrorInfo{ m_impl->lastErrorType, m_impl->lastErrorMessage };
    }

    UIFontStats UIContext::GetFontStats() const noexcept
    {
        if (!m_impl)
            return {};
        const UIFontSystemStats s = m_impl->fontSystem.GetStats();
        return UIFontStats{
            s.atlasPageCount,
            s.atlasMemoryBytes,
            s.glyphCacheHits,
            s.glyphCacheMisses,
            s.atlasEvictions,
            s.atlasExhaustions
        };
    }

    UIFontId UIContext::LoadFontFromMemory(const void* data, size_t sizeBytes, std::string_view debugName)
    {
        return m_impl ? m_impl->fontSystem.LoadFontFromMemory(data, sizeBytes, debugName) : UIFontId{};
    }

    UIFontId UIContext::LoadFontFromFile(std::string_view path)
    {
        return m_impl ? m_impl->fontSystem.LoadFontFromFile(path) : UIFontId{};
    }

    bool UIContext::AddFallbackFont(UIFontId primary, UIFontId fallback)
    {
        return m_impl ? m_impl->fontSystem.AddFallbackFont(primary, fallback) : false;
    }

    void UIContext::PrewarmDefaultFont(uint16_t fontSize)
    {
        if (m_impl)
            m_impl->fontSystem.PrewarmDefaultFont(fontSize);
    }

    const std::vector<UIHitRegion>& UIContext::GetHitRegions() const noexcept
    {
        return m_impl->completedHitRegions;
    }

    UIImageId UIContext::RegisterTexture(TextureHandle texture, uint32_t width, uint32_t height)
    {
        if (!m_impl || !texture.IsValid())
            return {};
        const uint32_t id = m_impl->nextImageId++;
        m_impl->registeredImages.emplace(id, UIImageRecord{ texture, width, height });
        return UIImageId{ id };
    }

    void UIContext::UnregisterTexture(UIImageId image)
    {
        if (!m_impl || !image.IsValid())
            return;
        m_impl->registeredImages.erase(image.value);
    }
}
