#pragma once
#include <Engine/Core.h>
#include <Engine/UI/UITypes.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>

namespace Zero
{
    class UIBuilder;
    struct UIBuilderImpl;

    class ZERO_API UICustomDrawCtx
    {
    public:
        void AddTriangle(UIVec2 p0, UIVec2 p1, UIVec2 p2, UIColor color,
                         UIVec2 uv0 = { 0.0f, 0.0f }, UIVec2 uv1 = { 0.0f, 0.0f }, UIVec2 uv2 = { 0.0f, 0.0f });
        void AddQuad(UIVec2 p0, UIVec2 p1, UIVec2 p2, UIVec2 p3, UIColor color,
                     UIVec2 uv0 = { 0.0f, 0.0f }, UIVec2 uv1 = { 1.0f, 0.0f },
                     UIVec2 uv2 = { 1.0f, 1.0f }, UIVec2 uv3 = { 0.0f, 1.0f });
        void AddRect(const UIRect& rect, UIColor color, UICornerRadius radius = {});
        void AddLine(UIVec2 a, UIVec2 b, float thickness, UIColor color);

    private:
        friend class UIGeometryEncoder;
        explicit UICustomDrawCtx(void* encoderState) noexcept : m_state(encoderState) {}
        void* m_state = nullptr;
    };

    using UICustomDrawFn = void (*)(UICustomDrawCtx& ctx, const UIRect& bounds, UIColor backgroundColor, const void* payload);

    struct ZERO_API UIContainerDesc
    {
        std::string_view key{};
        uint32_t keyIndex = 0;
        UIElementId id{};

        UILayoutDirection direction = UILayoutDirection::LeftToRight;
        UISizing sizing{};
        UIPadding padding{};
        uint16_t gap = 0;
        UIAlignX alignX = UIAlignX::Left;
        UIAlignY alignY = UIAlignY::Top;

        UIColor backgroundColor = UIColor::Transparent();
        UICornerRadius cornerRadius{};
        UIBorderConfig border{};
        UIClipConfig clip{};
        UIFloatingConfig floating{};
        float aspectRatio = 0.0f;
        bool modal = false;
        bool focusable = false;
        bool interactive = false;
    };

    struct ZERO_API UIButtonDesc
    {
        std::string_view key{};
        uint32_t keyIndex = 0;
        std::string_view label{};
        UISizing sizing{};
        UIPadding padding = UIPadding::Symmetric(12, 8);
        UIColor backgroundColor = UIColor::RGBA(48, 54, 68, 255);
        UIColor hoverColor = UIColor::RGBA(68, 78, 98, 255);
        UIColor pressedColor = UIColor::RGBA(36, 42, 54, 255);
        UIColor focusBorderColor = UIColor::RGBA(120, 185, 255, 255);
        UICornerRadius cornerRadius = UICornerRadius::All(4.0f);
        UITextStyle textStyle{};
        bool disabled = false;
    };

    class ZERO_API UIScope
    {
    public:
        ~UIScope();
        UIScope(const UIScope&) = delete;
        UIScope& operator=(const UIScope&) = delete;
        UIScope(UIScope&& other) noexcept;
        UIScope& operator=(UIScope&& other) noexcept;

        void Close();
        [[nodiscard]] UIElementId GetId() const noexcept { return m_id; }

    private:
        friend class UIBuilder;
        UIScope(UIBuilder* builder, UIElementId id) noexcept;

        UIBuilder* m_builder = nullptr;
        UIElementId m_id{};
        bool m_active = false;
    };

    class ZERO_API UIBuilder
    {
    public:
        explicit UIBuilder(UIBuilderImpl* impl) noexcept : m_impl(impl) {}

        [[nodiscard]] UIElementId MakeId(std::string_view key, uint32_t index = 0) const;

        void PushScreenScope(std::string_view screenName);
        void PopScreenScope();

        [[nodiscard]] UIScope BeginContainer(const UIContainerDesc& desc);
        [[nodiscard]] UIScope Row(std::string_view key = {}, UISizing sizing = {}, uint16_t gap = 0, UIPadding padding = {});
        [[nodiscard]] UIScope Column(std::string_view key = {}, UISizing sizing = {}, uint16_t gap = 0, UIPadding padding = {});

        void Text(std::string_view text, const UITextStyle& style = {});
        void Image(const UIImageStyle& style, const UISizing& sizing = {}, std::string_view key = {}, uint32_t keyIndex = 0);

        bool Button(const UIButtonDesc& desc);

        void Custom(const UIContainerDesc& desc, UICustomDrawFn fn, const void* payload = nullptr, size_t payloadSize = 0, size_t payloadAlign = alignof(std::max_align_t));

        template<typename PayloadT>
        void Custom(const UIContainerDesc& desc, void (*fn)(UICustomDrawCtx&, const UIRect&, UIColor, const PayloadT&), const PayloadT& payload)
        {
            static_assert(std::is_trivially_copyable_v<PayloadT>, "Custom UI payload must be trivially copyable");
            CustomTypedThunk<PayloadT> wrapper{ fn, payload };
            Custom(desc, &CustomTypedThunk<PayloadT>::Invoke, &wrapper, sizeof(wrapper), alignof(CustomTypedThunk<PayloadT>));
        }

        [[nodiscard]] bool IsHovered(UIElementId id) const noexcept;
        [[nodiscard]] bool IsFocused(UIElementId id) const noexcept;
        [[nodiscard]] bool IsPressed(UIElementId id) const noexcept;
        [[nodiscard]] bool WasActivated(UIElementId id) const noexcept;
        [[nodiscard]] bool WasModalDismissed() const noexcept;

        [[nodiscard]] float GetLayoutWidth() const noexcept;
        [[nodiscard]] float GetLayoutHeight() const noexcept;

    private:
        friend class UIScope;
        friend class UIContext;

        template<typename PayloadT>
        struct CustomTypedThunk
        {
            void (*typedFn)(UICustomDrawCtx&, const UIRect&, UIColor, const PayloadT&);
            PayloadT payload;

            static void Invoke(UICustomDrawCtx& ctx, const UIRect& bounds, UIColor color, const void* raw)
            {
                const auto* self = static_cast<const CustomTypedThunk*>(raw);
                self->typedFn(ctx, bounds, color, self->payload);
            }
        };

        void EndContainer();

        UIBuilderImpl* m_impl = nullptr;
    };
}
