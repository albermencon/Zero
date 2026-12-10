#pragma once
#include <Engine/Core.h>
#include <cstdint>
#include <string_view>

namespace Zero
{
    struct ZERO_API UIColor
    {
        uint8_t r = 255;
        uint8_t g = 255;
        uint8_t b = 255;
        uint8_t a = 255;

        [[nodiscard]] static constexpr UIColor RGBA(uint8_t r_, uint8_t g_, uint8_t b_, uint8_t a_ = 255) noexcept
        {
            return { r_, g_, b_, a_ };
        }

        [[nodiscard]] static constexpr UIColor White(uint8_t a_ = 255) noexcept { return { 255, 255, 255, a_ }; }
        [[nodiscard]] static constexpr UIColor Black(uint8_t a_ = 255) noexcept { return { 0, 0, 0, a_ }; }
        [[nodiscard]] static constexpr UIColor Transparent() noexcept { return { 0, 0, 0, 0 }; }

        constexpr bool operator==(const UIColor& other) const noexcept = default;
    };

    struct ZERO_API UIVec2
    {
        float x = 0.0f;
        float y = 0.0f;
        constexpr bool operator==(const UIVec2& other) const noexcept = default;
    };

    struct ZERO_API UIRect
    {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;

        [[nodiscard]] constexpr bool Contains(float px, float py) const noexcept
        {
            return px >= x && px < (x + width) && py >= y && py < (y + height);
        }

        constexpr bool operator==(const UIRect& other) const noexcept = default;
    };

    struct ZERO_API UICornerRadius
    {
        float topLeft = 0.0f;
        float topRight = 0.0f;
        float bottomLeft = 0.0f;
        float bottomRight = 0.0f;

        [[nodiscard]] static constexpr UICornerRadius All(float radius) noexcept
        {
            return { radius, radius, radius, radius };
        }

        [[nodiscard]] constexpr bool IsZero() const noexcept
        {
            return topLeft <= 0.0f && topRight <= 0.0f && bottomLeft <= 0.0f && bottomRight <= 0.0f;
        }
    };

    struct ZERO_API UIPadding
    {
        uint16_t left = 0;
        uint16_t right = 0;
        uint16_t top = 0;
        uint16_t bottom = 0;

        [[nodiscard]] static constexpr UIPadding All(uint16_t value) noexcept
        {
            return { value, value, value, value };
        }

        [[nodiscard]] static constexpr UIPadding Symmetric(uint16_t horizontal, uint16_t vertical) noexcept
        {
            return { horizontal, horizontal, vertical, vertical };
        }
    };

    enum class ZERO_API UISizingType : uint8_t
    {
        Fit = 0,
        Grow,
        Percent,
        Fixed
    };

    struct ZERO_API UISizingAxis
    {
        UISizingType type = UISizingType::Fit;
        float min = 0.0f;
        float max = 0.0f;
        float percent = 0.0f;

        [[nodiscard]] static constexpr UISizingAxis Fit(float minSize = 0.0f, float maxSize = 0.0f) noexcept
        {
            return { UISizingType::Fit, minSize, maxSize, 0.0f };
        }

        [[nodiscard]] static constexpr UISizingAxis Grow(float minSize = 0.0f, float maxSize = 0.0f) noexcept
        {
            return { UISizingType::Grow, minSize, maxSize, 0.0f };
        }

        [[nodiscard]] static constexpr UISizingAxis Fixed(float sizePx) noexcept
        {
            return { UISizingType::Fixed, sizePx, sizePx, 0.0f };
        }

        [[nodiscard]] static constexpr UISizingAxis Percent(float fraction) noexcept
        {
            return { UISizingType::Percent, 0.0f, 0.0f, fraction };
        }
    };

    struct ZERO_API UISizing
    {
        UISizingAxis width = UISizingAxis::Fit();
        UISizingAxis height = UISizingAxis::Fit();

        [[nodiscard]] static constexpr UISizing Fixed(float w, float h) noexcept
        {
            return { UISizingAxis::Fixed(w), UISizingAxis::Fixed(h) };
        }

        [[nodiscard]] static constexpr UISizing Fill() noexcept
        {
            return { UISizingAxis::Grow(), UISizingAxis::Grow() };
        }
    };

    enum class ZERO_API UILayoutDirection : uint8_t
    {
        LeftToRight = 0,
        TopToBottom
    };

    enum class ZERO_API UIAlignX : uint8_t
    {
        Left = 0,
        Right,
        Center
    };

    enum class ZERO_API UIAlignY : uint8_t
    {
        Top = 0,
        Bottom,
        Center
    };

    struct ZERO_API UIClipConfig
    {
        bool horizontal = false;
        bool vertical = false;
        UIVec2 childOffset{};
    };

    enum class ZERO_API UIFloatingAttachPoint : uint8_t
    {
        LeftTop = 0,
        LeftCenter,
        LeftBottom,
        CenterTop,
        CenterCenter,
        CenterBottom,
        RightTop,
        RightCenter,
        RightBottom
    };

    enum class ZERO_API UIFloatingAttachTo : uint8_t
    {
        None = 0,
        Parent,
        ElementWithId,
        Root
    };

    enum class ZERO_API UIFloatingClipTo : uint8_t
    {
        None = 0,
        AttachedParent
    };

    enum class ZERO_API UIPointerCaptureMode : uint8_t
    {
        Capture = 0,
        Passthrough
    };

    struct ZERO_API UIElementId
    {
        uint32_t value = 0;

        [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0; }
        constexpr bool operator==(const UIElementId& other) const noexcept = default;
    };

    struct ZERO_API UIFloatingConfig
    {
        UIVec2 offset{};
        UIVec2 expand{};
        UIElementId parentId{};
        int16_t zIndex = 0;
        UIFloatingAttachPoint elementAttach = UIFloatingAttachPoint::LeftTop;
        UIFloatingAttachPoint parentAttach = UIFloatingAttachPoint::LeftTop;
        UIPointerCaptureMode pointerCapture = UIPointerCaptureMode::Capture;
        UIFloatingAttachTo attachTo = UIFloatingAttachTo::None;
        UIFloatingClipTo clipTo = UIFloatingClipTo::None;
    };

    struct ZERO_API UIBorderWidth
    {
        uint16_t left = 0;
        uint16_t right = 0;
        uint16_t top = 0;
        uint16_t bottom = 0;
        uint16_t betweenChildren = 0;

        [[nodiscard]] static constexpr UIBorderWidth Outside(uint16_t w) noexcept
        {
            return { w, w, w, w, 0 };
        }

        [[nodiscard]] static constexpr UIBorderWidth All(uint16_t w) noexcept
        {
            return { w, w, w, w, w };
        }
    };

    struct ZERO_API UIBorderConfig
    {
        UIColor color = UIColor::Transparent();
        UIBorderWidth width{};

        [[nodiscard]] static constexpr UIBorderConfig Outside(uint16_t w, UIColor c) noexcept
        {
            return { c, UIBorderWidth::Outside(w) };
        }

        [[nodiscard]] static constexpr UIBorderConfig All(uint16_t w, UIColor c) noexcept
        {
            return { c, UIBorderWidth::All(w) };
        }
    };

    struct ZERO_API UIFontId
    {
        uint16_t value = 0;
        constexpr bool operator==(const UIFontId& other) const noexcept = default;
    };

    struct ZERO_API UIImageId
    {
        uint32_t value = 0;
        [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0; }
        constexpr bool operator==(const UIImageId& other) const noexcept = default;
    };

    enum class ZERO_API UIWrapMode : uint8_t
    {
        Words = 0,
        Newlines,
        None
    };

    enum class ZERO_API UITextAlign : uint8_t
    {
        Left = 0,
        Center,
        Right
    };

    struct ZERO_API UITextStyle
    {
        UIColor color = UIColor::White();
        UIFontId fontId{};
        uint16_t fontSize = 16;
        uint16_t letterSpacing = 0;
        uint16_t lineHeight = 0;
        UIWrapMode wrapMode = UIWrapMode::Words;
        UITextAlign align = UITextAlign::Left;
    };

    struct ZERO_API UIImageStyle
    {
        UIImageId image{};
        UIColor tint = UIColor::White();
        UICornerRadius cornerRadius{};
        float u0 = 0.0f;
        float v0 = 0.0f;
        float u1 = 1.0f;
        float v1 = 1.0f;
    };
}
