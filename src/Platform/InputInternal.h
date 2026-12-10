#pragma once
#include <Engine/Input/KeyCode.h>
#include <Engine/Input/MouseButton.h>
#include <cstdint>
#include <Engine/Platform.h>

namespace Zero
{
    namespace Input
    {
        void SetKeyState(KeyCode key, bool pressed);
        void SetMouseButtonState(MouseButton button, bool pressed);
        void SetMousePosition(float x, float y);
        void ResetOnFocusLost();
        void SetGameplayCapture(bool wantsMouse, bool wantsKeyboard,
                                uint8_t swallowedMouseMask, const uint8_t blockedKeysMask[64]);

        void UpdateInput();

        static ZERO_FORCE_INLINE void SetBit(uint8_t state[64], int idx)
        {
            state[idx >> 3] |= (1u << (idx & 7));
        }

        static ZERO_FORCE_INLINE void ClearBit(uint8_t state[64], int idx)
        {
            state[idx >> 3] &= ~(1u << (idx & 7));
        }
    }
}
