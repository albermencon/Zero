#include "pch.h"
#include "UI/UIInputRouter.h"
#include "UI/ClayBackend.h"
#include "Platform/InputInternal.h"
#include <Engine/Input/Input.h>
#include <Engine/Input/KeyCode.h>
#include <Engine/Input/MouseButton.h>
#include <algorithm>
#include <cstring>

namespace Zero
{
    bool UIInputRouter::ContainsRegion(const UIHitRegion& region, UIVec2 pos) const noexcept
    {
        if (!region.bounds.Contains(pos.x, pos.y))
            return false;
        if (region.hasClip && !region.clipBounds.Contains(pos.x, pos.y))
            return false;
        return true;
    }

    UIInputRouter::HitTestResult UIInputRouter::HitTest(UIVec2 layoutPos, const std::vector<UIHitRegion>& regions) const noexcept
    {
        HitTestResult result{};
        const int16_t minZ = m_activeModalId.IsValid() ? m_activeModalZIndex : INT16_MIN;
        int16_t captureFloorZ = minZ;
        bool foundBlockingPointer = false;

        for (size_t i = regions.size(); i > 0; --i)
        {
            const UIHitRegion& r = regions[i - 1];
            if (r.zIndex < captureFloorZ)
                break;
            if (!ContainsRegion(r, layoutPos))
                continue;

            if (!foundBlockingPointer)
            {
                if (r.interactive && !result.interactiveId.IsValid())
                {
                    result.interactiveId = r.id;
                    result.capturesPointer = true;
                    foundBlockingPointer = true;
                    captureFloorZ = std::max(captureFloorZ, r.zIndex);
                }
                else if (r.modal || (r.capturesPointer && !r.scrollContainer))
                {
                    result.capturesPointer = true;
                    foundBlockingPointer = true;
                    captureFloorZ = std::max(captureFloorZ, r.zIndex);
                }
                else if (r.scrollContainer && r.capturesPointer)
                {
                    result.capturesPointer = true;
                }
            }

            if (r.scrollContainer && !result.scrollId.IsValid())
                result.scrollId = r.id;

            if (foundBlockingPointer && result.scrollId.IsValid())
                return result;
        }

        if (m_activeModalId.IsValid())
            result.capturesPointer = true;

        return result;
    }

    bool UIInputRouter::IsFocusableInLayout(UIElementId id, const std::vector<UIHitRegion>& regions) const noexcept
    {
        if (!id.IsValid())
            return false;
        const int16_t minZ = m_activeModalId.IsValid() ? m_activeModalZIndex : INT16_MIN;
        for (const auto& r : regions)
        {
            if (r.id == id && r.focusable && r.zIndex >= minZ)
                return true;
        }
        return false;
    }

    void UIInputRouter::MarkBlockedKey(int key, bool blocked) noexcept
    {
        if (key < 0 || key >= 400)
            return;
        if (blocked)
            Input::SetBit(m_blockedKeys, key);
        else
            Input::ClearBit(m_blockedKeys, key);
    }

    bool UIInputRouter::IsKeyBlocked(int key) const noexcept
    {
        if (key < 0 || key >= 400)
            return false;
        return ((m_blockedKeys[key >> 3] >> (key & 7)) & 1u) != 0;
    }

    void UIInputRouter::UpdateCaptureFlags(const std::vector<UIHitRegion>& regions) noexcept
    {
        const bool pointerCapturingRegion = m_hasPointerPos && HitTest(m_pointerLayout, regions).capturesPointer;
        m_wantsMouse = m_toolWantsMouse || m_activeModalId.IsValid() || m_pointerCaptured || pointerCapturingRegion;
        m_wantsKeyboard = m_toolWantsKeyboard || m_activeModalId.IsValid() || m_focusedId.IsValid();
    }

    void UIInputRouter::OnLayoutPublished(std::vector<UIHitRegion>& regions)
    {
        std::stable_sort(regions.begin(), regions.end(), [](const UIHitRegion& a, const UIHitRegion& b) {
            return a.zIndex < b.zIndex;
        });

        m_activeModalId = {};
        m_activeModalZIndex = 0;
        for (size_t i = regions.size(); i > 0; --i)
        {
            if (regions[i - 1].modal)
            {
                m_activeModalId = regions[i - 1].id;
                m_activeModalZIndex = regions[i - 1].zIndex;
                break;
            }
        }

        if (m_focusedId.IsValid() && !IsFocusableInLayout(m_focusedId, regions))
            m_focusedId = {};

        if (m_pressedId.IsValid())
        {
            bool found = false;
            const int16_t minZ = m_activeModalId.IsValid() ? m_activeModalZIndex : INT16_MIN;
            for (const auto& r : regions)
            {
                if (r.id == m_pressedId && r.interactive && r.zIndex >= minZ)
                {
                    found = true;
                    break;
                }
            }
            if (!found)
            {
                m_pressedId = {};
                m_pressedSource = -1;
                m_pointerCaptured = false;
            }
        }

        if (m_hasPointerPos && !m_toolWantsMouse)
            m_hoveredId = HitTest(m_pointerLayout, regions).interactiveId;
        else
            m_hoveredId = {};

        UpdateCaptureFlags(regions);
        SyncGameplayInputState();
    }

    void UIInputRouter::TransferToBuilder(UIBuilderImpl& builder) noexcept
    {
        builder.hoveredId = m_hoveredId;
        builder.focusedId = m_focusedId;
        builder.pressedId = m_pressedId;
        builder.activatedId = m_pendingActivatedId;
        builder.modalDismissed = m_modalDismissRequested;

        m_pendingActivatedId = {};
        m_modalDismissRequested = false;
    }

    void UIInputRouter::ClearBuilderTransient(UIBuilderImpl& builder) noexcept
    {
        builder.activatedId = {};
        builder.modalDismissed = false;
    }

    void UIInputRouter::SetPointerPosition(float windowX, float windowY, UIVec2 layoutPos,
                                           const std::vector<UIHitRegion>& regions, bool toolWantsMouse)
    {
        m_toolWantsMouse = toolWantsMouse;
        m_pointerWindow = { windowX, windowY };
        m_pointerLayout = layoutPos;
        m_hasPointerPos = true;

        if (toolWantsMouse)
        {
            m_hoveredId = {};
            if (m_pressedSource >= 0)
            {
                m_pressedId = {};
                m_pressedSource = -1;
                m_pointerCaptured = false;
            }
        }
        else
        {
            m_hoveredId = HitTest(m_pointerLayout, regions).interactiveId;
        }

        UpdateCaptureFlags(regions);
        SyncGameplayInputState();
    }

    bool UIInputRouter::OnMouseButton(int button, bool pressed, const std::vector<UIHitRegion>& regions, bool toolWantsMouse)
    {
        m_toolWantsMouse = toolWantsMouse;
        const bool validMaskBit = (button >= 0 && button < 8);
        const uint8_t bit = validMaskBit ? static_cast<uint8_t>(1u << button) : 0u;

        if (toolWantsMouse)
        {
            if (m_pressedSource >= 0)
            {
                m_pressedId = {};
                m_pressedSource = -1;
                m_pointerCaptured = false;
            }
            if (!pressed && validMaskBit && (m_uiOwnedMouseMask & bit) != 0)
                m_uiOwnedMouseMask &= ~bit;
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return false;
        }

        if (pressed)
        {
            const HitTestResult hit = m_hasPointerPos ? HitTest(m_pointerLayout, regions) : HitTestResult{};
            if (button == static_cast<int>(MouseButton::Left) && hit.interactiveId.IsValid())
            {
                m_pressedId = hit.interactiveId;
                m_pressedSource = button;
                m_hoveredId = hit.interactiveId;
                m_pointerCaptured = true;
                if (IsFocusableInLayout(hit.interactiveId, regions))
                    m_focusedId = hit.interactiveId;
                m_uiOwnedMouseMask |= bit;
                UpdateCaptureFlags(regions);
                SyncGameplayInputState();
                return true;
            }

            if (hit.capturesPointer || m_activeModalId.IsValid())
            {
                if (validMaskBit)
                    m_uiOwnedMouseMask |= bit;
                UpdateCaptureFlags(regions);
                SyncGameplayInputState();
                return true;
            }

            if (m_focusedId.IsValid())
                m_focusedId = {};

            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return false;
        }

        const bool wasOwned = validMaskBit && ((m_uiOwnedMouseMask & bit) != 0);
        if (wasOwned)
        {
            m_uiOwnedMouseMask &= ~bit;
            if (button == m_pressedSource && m_pressedId.IsValid())
            {
                const HitTestResult hit = m_hasPointerPos ? HitTest(m_pointerLayout, regions) : HitTestResult{};
                if (hit.interactiveId == m_pressedId)
                    m_pendingActivatedId = m_pressedId;
                m_hoveredId = hit.interactiveId;
                m_pressedId = {};
                m_pressedSource = -1;
                m_pointerCaptured = false;
            }
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return true;
        }

        if (m_activeModalId.IsValid())
        {
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return true;
        }

        UpdateCaptureFlags(regions);
        SyncGameplayInputState();
        return false;
    }

    bool UIInputRouter::OnMouseScroll(float deltaX, float deltaY, const std::vector<UIHitRegion>& regions,
                                      bool toolWantsMouse, void (*applyScroll)(void* ctx, float dx, float dy), void* scrollCtx)
    {
        m_toolWantsMouse = toolWantsMouse;
        if (toolWantsMouse)
        {
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return false;
        }

        if (m_hasPointerPos)
        {
            const HitTestResult hit = HitTest(m_pointerLayout, regions);
            if (hit.scrollId.IsValid() && applyScroll)
            {
                applyScroll(scrollCtx, deltaX, deltaY);
                UpdateCaptureFlags(regions);
                SyncGameplayInputState();
                return true;
            }
        }

        if (m_activeModalId.IsValid())
        {
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return true;
        }

        return false;
    }

    bool UIInputRouter::OnKey(int key, bool pressed, bool repeat, const std::vector<UIHitRegion>& regions, bool toolWantsKeyboard)
    {
        m_toolWantsKeyboard = toolWantsKeyboard;

        if (toolWantsKeyboard)
        {
            if (m_pressedSource == -2)
            {
                m_pressedId = {};
                m_pressedSource = -1;
            }
            if (!pressed)
                MarkBlockedKey(key, false);
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return false;
        }

        if (!pressed)
        {
            const bool wasBlocked = IsKeyBlocked(key);
            if (wasBlocked)
            {
                MarkBlockedKey(key, false);
                const bool isActivateKey =
                    (key == static_cast<int>(KeyCode::Enter) || key == static_cast<int>(KeyCode::Space));
                if (isActivateKey && m_pressedSource == -2 && m_pressedId.IsValid())
                {
                    if (m_pressedId == m_focusedId && IsFocusableInLayout(m_focusedId, regions))
                        m_pendingActivatedId = m_pressedId;
                    m_pressedId = {};
                    m_pressedSource = -1;
                }
                UpdateCaptureFlags(regions);
                SyncGameplayInputState();
                return true;
            }

            if (m_activeModalId.IsValid())
                return true;

            return false;
        }

        const bool hasModal = m_activeModalId.IsValid();
        const bool hasFocus = m_focusedId.IsValid();

        if (!hasModal && !hasFocus)
            return false;

        if (!repeat && hasModal && key == static_cast<int>(KeyCode::Escape))
        {
            m_modalDismissRequested = true;
            m_pressedId = {};
            m_pressedSource = -1;
            MarkBlockedKey(key, true);
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return true;
        }

        const bool isTab = (key == static_cast<int>(KeyCode::Tab));
        const bool isNextArrow = (key == static_cast<int>(KeyCode::Down) || key == static_cast<int>(KeyCode::Right));
        const bool isPrevArrow = (key == static_cast<int>(KeyCode::Up) || key == static_cast<int>(KeyCode::Left));

        if (isTab || isNextArrow || isPrevArrow)
        {
            const int16_t minZ = hasModal ? m_activeModalZIndex : INT16_MIN;
            std::vector<UIElementId> focusables;
            focusables.reserve(regions.size());
            for (const auto& r : regions)
            {
                if (r.focusable && r.zIndex >= minZ)
                    focusables.push_back(r.id);
            }

            if (!focusables.empty())
            {
                const bool shiftDown = Input::IsKeyPressed(KeyCode::LeftShift) || Input::IsKeyPressed(KeyCode::RightShift);
                const bool backwards = (isTab && shiftDown) || isPrevArrow;
                auto it = std::find(focusables.begin(), focusables.end(), m_focusedId);
                if (it == focusables.end())
                {
                    m_focusedId = backwards ? focusables.back() : focusables.front();
                }
                else
                {
                    const size_t idx = static_cast<size_t>(std::distance(focusables.begin(), it));
                    const size_t n = focusables.size();
                    const size_t nextIdx = backwards ? ((idx + n - 1u) % n) : ((idx + 1u) % n);
                    m_focusedId = focusables[nextIdx];
                }

                if (m_pressedSource == -2 && m_pressedId != m_focusedId)
                {
                    m_pressedId = {};
                    m_pressedSource = -1;
                }
            }

            MarkBlockedKey(key, true);
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return true;
        }

        if (!repeat && hasFocus &&
            (key == static_cast<int>(KeyCode::Enter) || key == static_cast<int>(KeyCode::Space)) &&
            IsFocusableInLayout(m_focusedId, regions))
        {
            m_pressedId = m_focusedId;
            m_pressedSource = -2;
            MarkBlockedKey(key, true);
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return true;
        }

        if (hasModal)
        {
            MarkBlockedKey(key, true);
            UpdateCaptureFlags(regions);
            SyncGameplayInputState();
            return true;
        }

        return false;
    }

    void UIInputRouter::NotifyToolCapture(bool toolWantsMouse, bool toolWantsKeyboard, const std::vector<UIHitRegion>& regions)
    {
        m_toolWantsMouse = toolWantsMouse;
        m_toolWantsKeyboard = toolWantsKeyboard;

        if (toolWantsMouse && m_pressedSource >= 0)
        {
            m_pressedId = {};
            m_pressedSource = -1;
            m_pointerCaptured = false;
            m_hoveredId = {};
        }

        if (toolWantsKeyboard && m_pressedSource == -2)
        {
            m_pressedId = {};
            m_pressedSource = -1;
        }

        UpdateCaptureFlags(regions);
        SyncGameplayInputState();
    }

    void UIInputRouter::OnFocusLost()
    {
        m_pressedId = {};
        m_pressedSource = -1;
        m_hoveredId = {};
        m_pendingActivatedId = {};
        m_pointerCaptured = false;
        m_uiOwnedMouseMask = 0;
        std::memset(m_blockedKeys, 0, sizeof(m_blockedKeys));
        m_wantsMouse = m_toolWantsMouse || m_activeModalId.IsValid();
        m_wantsKeyboard = m_toolWantsKeyboard || m_activeModalId.IsValid() || m_focusedId.IsValid();
        SyncGameplayInputState();
    }

    void UIInputRouter::OnLayoutInvalidated()
    {
        m_pressedId = {};
        m_pressedSource = -1;
        m_pendingActivatedId = {};
        m_hoveredId = {};
        m_pointerCaptured = false;
        SyncGameplayInputState();
    }

    void UIInputRouter::RequestFocus(UIElementId id, const std::vector<UIHitRegion>& regions) noexcept
    {
        if (!id.IsValid())
        {
            m_focusedId = {};
        }
        else if (regions.empty() || IsFocusableInLayout(id, regions))
        {
            m_focusedId = id;
        }
        UpdateCaptureFlags(regions);
        SyncGameplayInputState();
    }

    void UIInputRouter::SyncGameplayInputState() const
    {
        Input::SetGameplayCapture(m_wantsMouse, m_wantsKeyboard, m_uiOwnedMouseMask, m_blockedKeys);
    }
}
