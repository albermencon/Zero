#include "pch.h"
#include <Engine/Input/Input.h>
#include "Platform/InputInternal.h"
#include <cstring>

namespace Zero
{
    namespace Input
    {
        // 64 bytes = 512 bits, one bit per possible input.
        static uint8_t s_current[64] = {0};
        static uint8_t s_previous[64] = {0};
        static uint8_t s_justPressed[64] = {0};
        static uint8_t s_justReleased[64] = {0};
        static uint8_t s_blockedKeysMask[64] = {0};
        static uint8_t s_swallowedMouseMask = 0;
        static bool s_wantsMouseCapture = false;
        static bool s_wantsKeyboardCapture = false;
        static float s_mouseX = 0.0f;
        static float s_mouseY = 0.0f;

        // Mouse buttons occupy indices 400..407
        static constexpr int MOUSE_OFFSET = 400;

        static int MouseIndex(MouseButton btn)
        {
            return MOUSE_OFFSET + static_cast<int>(btn);
        }

        static ZERO_FORCE_INLINE bool TestBit(const uint8_t state[64], int idx) noexcept
        {
            if (idx < 0 || idx >= 512)
                return false;
            return ((state[idx >> 3] >> (idx & 7)) & 1u) != 0;
        }

        void SetKeyState(KeyCode key, bool pressed)
        {
            int idx = static_cast<int>(key);
            if (idx < 0 || idx >= MOUSE_OFFSET)
                return;
            if (pressed)
            {
                if (!TestBit(s_current, idx))
                    SetBit(s_justPressed, idx);
                SetBit(s_current, idx);
            }
            else
            {
                if (TestBit(s_current, idx))
                    SetBit(s_justReleased, idx);
                ClearBit(s_current, idx);
            }
        }

        void SetMouseButtonState(MouseButton button, bool pressed)
        {
            int btn = static_cast<int>(button);
            if (btn < 0 || btn >= 8)
                return;
            int idx = MOUSE_OFFSET + btn;
            if (pressed)
            {
                if (!TestBit(s_current, idx))
                    SetBit(s_justPressed, idx);
                SetBit(s_current, idx);
            }
            else
            {
                if (TestBit(s_current, idx))
                    SetBit(s_justReleased, idx);
                ClearBit(s_current, idx);
            }
        }

        void SetMousePosition(float x, float y)
        {
            s_mouseX = x;
            s_mouseY = y;
        }

        void ResetOnFocusLost()
        {
            std::memset(s_current, 0, sizeof(s_current));
            std::memset(s_previous, 0, sizeof(s_previous));
            std::memset(s_justPressed, 0, sizeof(s_justPressed));
            std::memset(s_justReleased, 0, sizeof(s_justReleased));
            std::memset(s_blockedKeysMask, 0, sizeof(s_blockedKeysMask));
            s_swallowedMouseMask = 0;
        }

        void SetGameplayCapture(bool wantsMouse, bool wantsKeyboard,
                                uint8_t swallowedMouseMask, const uint8_t blockedKeysMask[64])
        {
            s_wantsMouseCapture = wantsMouse;
            s_wantsKeyboardCapture = wantsKeyboard;
            s_swallowedMouseMask = swallowedMouseMask;
            if (blockedKeysMask)
                std::memcpy(s_blockedKeysMask, blockedKeysMask, 64);
            else
                std::memset(s_blockedKeysMask, 0, 64);
        }

        void UpdateInput()
        {
            std::memcpy(s_previous, s_current, 64);
            std::memset(s_justPressed, 0, 64);
            std::memset(s_justReleased, 0, 64);
        }

        bool IsKeyPressed(KeyCode key)
        {
            return TestBit(s_current, static_cast<int>(key));
        }

        bool IsMouseButtonPressed(MouseButton button)
        {
            return TestBit(s_current, MouseIndex(button));
        }

        bool IsKeyJustPressed(KeyCode key)
        {
            return TestBit(s_justPressed, static_cast<int>(key));
        }

        bool IsKeyJustReleased(KeyCode key)
        {
            return TestBit(s_justReleased, static_cast<int>(key));
        }

        bool IsMouseButtonJustPressed(MouseButton button)
        {
            return TestBit(s_justPressed, MouseIndex(button));
        }

        bool IsMouseButtonJustReleased(MouseButton button)
        {
            return TestBit(s_justReleased, MouseIndex(button));
        }

        std::pair<float, float> GetMousePosition()
        {
            return { s_mouseX, s_mouseY };
        }

        bool IsGameplayKeyPressed(KeyCode key)
        {
            const int idx = static_cast<int>(key);
            if (s_wantsKeyboardCapture || TestBit(s_blockedKeysMask, idx))
                return false;
            return TestBit(s_current, idx);
        }

        bool IsGameplayMouseButtonPressed(MouseButton button)
        {
            const int btn = static_cast<int>(button);
            if (s_wantsMouseCapture)
                return false;
            if (btn >= 0 && btn < 8 && ((s_swallowedMouseMask >> btn) & 1u) != 0)
                return false;
            return TestBit(s_current, MouseIndex(button));
        }

        bool IsGameplayKeyJustPressed(KeyCode key)
        {
            const int idx = static_cast<int>(key);
            if (s_wantsKeyboardCapture || TestBit(s_blockedKeysMask, idx))
                return false;
            return TestBit(s_justPressed, idx);
        }

        bool IsGameplayMouseButtonJustPressed(MouseButton button)
        {
            const int btn = static_cast<int>(button);
            if (s_wantsMouseCapture)
                return false;
            if (btn >= 0 && btn < 8 && ((s_swallowedMouseMask >> btn) & 1u) != 0)
                return false;
            return TestBit(s_justPressed, MouseIndex(button));
        }

        bool IsGameplayMouseButtonJustReleased(MouseButton button)
        {
            const int btn = static_cast<int>(button);
            if (s_wantsMouseCapture)
                return false;
            if (btn >= 0 && btn < 8 && ((s_swallowedMouseMask >> btn) & 1u) != 0)
                return false;
            return TestBit(s_justReleased, MouseIndex(button));
        }

        bool WantsMouseCapture()
        {
            return s_wantsMouseCapture;
        }

        bool WantsKeyboardCapture()
        {
            return s_wantsKeyboardCapture;
        }
    }
}
