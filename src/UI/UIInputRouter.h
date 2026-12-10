#pragma once
#include <Engine/UI/UIFrame.h>
#include <Engine/UI/UITypes.h>
#include <cstdint>
#include <vector>

namespace Zero
{
    struct UIBuilderImpl;
    class Event;

    class UIInputRouter
    {
    public:
        void OnLayoutPublished(std::vector<UIHitRegion>& regions);
        void TransferToBuilder(UIBuilderImpl& builder) noexcept;
        void ClearBuilderTransient(UIBuilderImpl& builder) noexcept;

        void SetPointerPosition(float windowX, float windowY, UIVec2 layoutPos,
                                const std::vector<UIHitRegion>& regions, bool toolWantsMouse);
        bool OnMouseButton(int button, bool pressed, const std::vector<UIHitRegion>& regions, bool toolWantsMouse);
        bool OnMouseScroll(float deltaX, float deltaY, const std::vector<UIHitRegion>& regions,
                           bool toolWantsMouse, void (*applyScroll)(void* ctx, float dx, float dy), void* scrollCtx);
        bool OnKey(int key, bool pressed, bool repeat, const std::vector<UIHitRegion>& regions, bool toolWantsKeyboard);

        void NotifyToolCapture(bool toolWantsMouse, bool toolWantsKeyboard, const std::vector<UIHitRegion>& regions);
        void OnFocusLost();
        void OnLayoutInvalidated();
        void RequestFocus(UIElementId id, const std::vector<UIHitRegion>& regions) noexcept;

        void SyncGameplayInputState() const;

        [[nodiscard]] UIElementId GetHoveredId() const noexcept { return m_hoveredId; }
        [[nodiscard]] UIElementId GetFocusedId() const noexcept { return m_focusedId; }
        [[nodiscard]] UIElementId GetPressedId() const noexcept { return m_pressedId; }
        [[nodiscard]] UIElementId GetActiveModalId() const noexcept { return m_activeModalId; }
        [[nodiscard]] bool WantsMouse() const noexcept { return m_wantsMouse; }
        [[nodiscard]] bool WantsKeyboard() const noexcept { return m_wantsKeyboard; }
        [[nodiscard]] bool HasPointerPos() const noexcept { return m_hasPointerPos; }
        [[nodiscard]] UIVec2 GetPointerWindow() const noexcept { return m_pointerWindow; }
        [[nodiscard]] UIVec2 GetPointerLayout() const noexcept { return m_pointerLayout; }

    private:
        struct HitTestResult
        {
            UIElementId interactiveId{};
            UIElementId scrollId{};
            bool capturesPointer = false;
        };

        [[nodiscard]] HitTestResult HitTest(UIVec2 layoutPos, const std::vector<UIHitRegion>& regions) const noexcept;
        [[nodiscard]] bool ContainsRegion(const UIHitRegion& region, UIVec2 pos) const noexcept;
        [[nodiscard]] bool IsFocusableInLayout(UIElementId id, const std::vector<UIHitRegion>& regions) const noexcept;
        void UpdateCaptureFlags(const std::vector<UIHitRegion>& regions) noexcept;
        void MarkBlockedKey(int key, bool blocked) noexcept;
        [[nodiscard]] bool IsKeyBlocked(int key) const noexcept;

        UIVec2 m_pointerWindow{};
        UIVec2 m_pointerLayout{};
        bool m_hasPointerPos = false;

        bool m_toolWantsMouse = false;
        bool m_toolWantsKeyboard = false;

        uint8_t m_uiOwnedMouseMask = 0;
        uint8_t m_blockedKeys[64]{};

        UIElementId m_activeModalId{};
        int16_t m_activeModalZIndex = 0;

        UIElementId m_hoveredId{};
        UIElementId m_focusedId{};
        UIElementId m_pressedId{};
        int32_t m_pressedSource = -1; // -1 none, 0..7 mouse button, -2 keyboard
        UIElementId m_pendingActivatedId{};
        bool m_modalDismissRequested = false;

        bool m_pointerCaptured = false;
        bool m_wantsMouse = false;
        bool m_wantsKeyboard = false;
    };
}
