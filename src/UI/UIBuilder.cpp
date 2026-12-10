#include "pch.h"
#include "UI/ClayBackend.h"
#include <Engine/UI/UIBuilder.h>
#include <cstring>

namespace Zero
{
    namespace
    {
        [[nodiscard]] Clay_SizingAxis ToClaySizingAxis(const UISizingAxis& axis) noexcept
        {
            Clay_SizingAxis out{};
            switch (axis.type)
            {
            case UISizingType::Fit:
                out.type = CLAY__SIZING_TYPE_FIT;
                out.size.minMax = { axis.min, axis.max };
                break;
            case UISizingType::Grow:
                out.type = CLAY__SIZING_TYPE_GROW;
                out.size.minMax = { axis.min, axis.max };
                break;
            case UISizingType::Percent:
                out.type = CLAY__SIZING_TYPE_PERCENT;
                out.size.percent = axis.percent;
                break;
            case UISizingType::Fixed:
                out.type = CLAY__SIZING_TYPE_FIXED;
                out.size.minMax = { axis.min, axis.max > 0.0f ? axis.max : axis.min };
                break;
            }
            return out;
        }

        [[nodiscard]] Clay_LayoutDirection ToClayDirection(UILayoutDirection dir) noexcept
        {
            return dir == UILayoutDirection::TopToBottom ? CLAY_TOP_TO_BOTTOM : CLAY_LEFT_TO_RIGHT;
        }

        [[nodiscard]] Clay_LayoutAlignmentX ToClayAlignX(UIAlignX align) noexcept
        {
            switch (align)
            {
            case UIAlignX::Right:  return CLAY_ALIGN_X_RIGHT;
            case UIAlignX::Center: return CLAY_ALIGN_X_CENTER;
            case UIAlignX::Left:
            default:               return CLAY_ALIGN_X_LEFT;
            }
        }

        [[nodiscard]] Clay_LayoutAlignmentY ToClayAlignY(UIAlignY align) noexcept
        {
            switch (align)
            {
            case UIAlignY::Bottom: return CLAY_ALIGN_Y_BOTTOM;
            case UIAlignY::Center: return CLAY_ALIGN_Y_CENTER;
            case UIAlignY::Top:
            default:               return CLAY_ALIGN_Y_TOP;
            }
        }

        [[nodiscard]] Clay_FloatingAttachPointType ToClayAttachPoint(UIFloatingAttachPoint pt) noexcept
        {
            switch (pt)
            {
            case UIFloatingAttachPoint::LeftTop:      return CLAY_ATTACH_POINT_LEFT_TOP;
            case UIFloatingAttachPoint::LeftCenter:   return CLAY_ATTACH_POINT_LEFT_CENTER;
            case UIFloatingAttachPoint::LeftBottom:   return CLAY_ATTACH_POINT_LEFT_BOTTOM;
            case UIFloatingAttachPoint::CenterTop:    return CLAY_ATTACH_POINT_CENTER_TOP;
            case UIFloatingAttachPoint::CenterCenter: return CLAY_ATTACH_POINT_CENTER_CENTER;
            case UIFloatingAttachPoint::CenterBottom: return CLAY_ATTACH_POINT_CENTER_BOTTOM;
            case UIFloatingAttachPoint::RightTop:     return CLAY_ATTACH_POINT_RIGHT_TOP;
            case UIFloatingAttachPoint::RightCenter:  return CLAY_ATTACH_POINT_RIGHT_CENTER;
            case UIFloatingAttachPoint::RightBottom:  return CLAY_ATTACH_POINT_RIGHT_BOTTOM;
            }
            return CLAY_ATTACH_POINT_LEFT_TOP;
        }

        [[nodiscard]] Clay_FloatingAttachToElement ToClayAttachTo(UIFloatingAttachTo attach) noexcept
        {
            switch (attach)
            {
            case UIFloatingAttachTo::Parent:        return CLAY_ATTACH_TO_PARENT;
            case UIFloatingAttachTo::ElementWithId: return CLAY_ATTACH_TO_ELEMENT_WITH_ID;
            case UIFloatingAttachTo::Root:          return CLAY_ATTACH_TO_ROOT;
            case UIFloatingAttachTo::None:
            default:                                return CLAY_ATTACH_TO_NONE;
            }
        }

        [[nodiscard]] Clay_FloatingClipToElement ToClayClipTo(UIFloatingClipTo clip) noexcept
        {
            return clip == UIFloatingClipTo::AttachedParent
                ? CLAY_CLIP_TO_ATTACHED_PARENT
                : CLAY_CLIP_TO_NONE;
        }

        [[nodiscard]] Clay_PointerCaptureMode ToClayCaptureMode(UIPointerCaptureMode mode) noexcept
        {
            return mode == UIPointerCaptureMode::Passthrough
                ? CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH
                : CLAY_POINTER_CAPTURE_MODE_CAPTURE;
        }

        [[nodiscard]] Clay_TextElementConfigWrapMode ToClayWrapMode(UIWrapMode mode) noexcept
        {
            switch (mode)
            {
            case UIWrapMode::Newlines: return CLAY_TEXT_WRAP_NEWLINES;
            case UIWrapMode::None:     return CLAY_TEXT_WRAP_NONE;
            case UIWrapMode::Words:
            default:                   return CLAY_TEXT_WRAP_WORDS;
            }
        }

        [[nodiscard]] Clay_TextAlignment ToClayTextAlign(UITextAlign align) noexcept
        {
            switch (align)
            {
            case UITextAlign::Center: return CLAY_TEXT_ALIGN_CENTER;
            case UITextAlign::Right:  return CLAY_TEXT_ALIGN_RIGHT;
            case UITextAlign::Left:
            default:                  return CLAY_TEXT_ALIGN_LEFT;
            }
        }

        [[nodiscard]] uint32_t HashBytesFNV1a(std::string_view sv, uint32_t seed) noexcept
        {
            uint32_t h = 2166136261u ^ seed;
            for (unsigned char c : sv)
            {
                h ^= c;
                h *= 16777619u;
            }
            return h ? h : 1u;
        }

        void PopulateClayDecl(Clay_ElementDeclaration& decl, const UIContainerDesc& desc, UIBuilderImpl* impl)
        {
            decl = {};

            if (desc.id.IsValid())
            {
                decl.id.id = desc.id.value;
            }
            else if (!desc.key.empty())
            {
                const Clay_String keyStr = impl->arena.StoreString(desc.key);
                const uint32_t parentId = Clay__GetParentElementId();
                const uint32_t seed = impl->CurrentScreenSeed() ^ (parentId * 0x9E3779B9u);
                decl.id = Clay__HashString(keyStr, desc.keyIndex, seed);
            }

            decl.layout.sizing.width = ToClaySizingAxis(desc.sizing.width);
            decl.layout.sizing.height = ToClaySizingAxis(desc.sizing.height);
            decl.layout.padding = { desc.padding.left, desc.padding.right, desc.padding.top, desc.padding.bottom };
            decl.layout.childGap = desc.gap;
            decl.layout.childAlignment = { ToClayAlignX(desc.alignX), ToClayAlignY(desc.alignY) };
            decl.layout.layoutDirection = ToClayDirection(desc.direction);

            decl.backgroundColor = ToClayColor(desc.backgroundColor);
            decl.cornerRadius = {
                desc.cornerRadius.topLeft,
                desc.cornerRadius.topRight,
                desc.cornerRadius.bottomLeft,
                desc.cornerRadius.bottomRight
            };

            decl.aspectRatio.aspectRatio = desc.aspectRatio;

            if (desc.border.width.left > 0 || desc.border.width.right > 0 ||
                desc.border.width.top > 0 || desc.border.width.bottom > 0 ||
                desc.border.width.betweenChildren > 0)
            {
                decl.border.color = ToClayColor(desc.border.color);
                decl.border.width = {
                    desc.border.width.left,
                    desc.border.width.right,
                    desc.border.width.top,
                    desc.border.width.bottom,
                    desc.border.width.betweenChildren
                };
            }

            decl.clip.horizontal = desc.clip.horizontal;
            decl.clip.vertical = desc.clip.vertical;
            decl.clip.childOffset = { desc.clip.childOffset.x, desc.clip.childOffset.y };

            if (desc.floating.attachTo != UIFloatingAttachTo::None)
            {
                decl.floating.offset = { desc.floating.offset.x, desc.floating.offset.y };
                decl.floating.expand = { desc.floating.expand.x, desc.floating.expand.y };
                decl.floating.parentId = desc.floating.parentId.value;
                decl.floating.zIndex = desc.floating.zIndex;
                decl.floating.attachPoints = {
                    ToClayAttachPoint(desc.floating.elementAttach),
                    ToClayAttachPoint(desc.floating.parentAttach)
                };
                decl.floating.pointerCaptureMode = ToClayCaptureMode(desc.floating.pointerCapture);
                decl.floating.attachTo = ToClayAttachTo(desc.floating.attachTo);
                decl.floating.clipTo = ToClayClipTo(desc.floating.clipTo);
            }
        }
    }

    UIScope::UIScope(UIBuilder* builder, UIElementId id) noexcept
        : m_builder(builder)
        , m_id(id)
        , m_active(builder != nullptr)
    {
    }

    UIScope::~UIScope()
    {
        Close();
    }

    UIScope::UIScope(UIScope&& other) noexcept
        : m_builder(other.m_builder)
        , m_id(other.m_id)
        , m_active(other.m_active)
    {
        other.m_builder = nullptr;
        other.m_id = {};
        other.m_active = false;
    }

    UIScope& UIScope::operator=(UIScope&& other) noexcept
    {
        if (this != &other)
        {
            Close();
            m_builder = other.m_builder;
            m_id = other.m_id;
            m_active = other.m_active;
            other.m_builder = nullptr;
            other.m_id = {};
            other.m_active = false;
        }
        return *this;
    }

    void UIScope::Close()
    {
        if (m_active && m_builder)
        {
            m_builder->EndContainer();
        }
        m_active = false;
        m_builder = nullptr;
    }

    UIElementId UIBuilder::MakeId(std::string_view key, uint32_t index) const
    {
        if (!m_impl || key.empty())
            return {};

        const Clay_String keyStr = m_impl->arena.StoreString(key);
        const uint32_t parentId = Clay__GetParentElementId();
        const uint32_t seed = m_impl->CurrentScreenSeed() ^ (parentId * 0x9E3779B9u);
        const Clay_ElementId cid = Clay__HashString(keyStr, index, seed);
        return UIElementId{ cid.id };
    }

    void UIBuilder::PushScreenScope(std::string_view screenName)
    {
        if (!m_impl)
            return;
        const uint32_t prev = m_impl->CurrentScreenSeed();
        m_impl->screenSeeds.push_back(HashBytesFNV1a(screenName, prev));
    }

    void UIBuilder::PopScreenScope()
    {
        if (m_impl && !m_impl->screenSeeds.empty())
            m_impl->screenSeeds.pop_back();
    }

    UIScope UIBuilder::BeginContainer(const UIContainerDesc& desc)
    {
        if (!m_impl)
            return UIScope(nullptr, {});

        Clay_ElementDeclaration decl{};
        PopulateClayDecl(decl, desc, m_impl);

        if (decl.id.id == 0 && (desc.modal || desc.focusable || desc.interactive || desc.clip.horizontal || desc.clip.vertical))
        {
            const Clay_String fallbackStr = m_impl->arena.StoreString("__ui_auto");
            const uint32_t parentId = Clay__GetParentElementId();
            const uint32_t seed = m_impl->CurrentScreenSeed() ^ (parentId * 0x9E3779B9u);
            decl.id = Clay__HashString(fallbackStr, static_cast<uint32_t>(m_impl->pendingHitRegions.size() + 1), seed);
        }

        if ((desc.clip.horizontal || desc.clip.vertical) && decl.id.id != 0 &&
            desc.clip.childOffset.x == 0.0f && desc.clip.childOffset.y == 0.0f)
        {
            const Clay_ScrollContainerData scrollData = Clay_GetScrollContainerData(decl.id);
            if (scrollData.found && scrollData.scrollPosition)
                decl.clip.childOffset = *scrollData.scrollPosition;
        }

        Clay__OpenElement();
        Clay__ConfigureOpenElementPtr(&decl);
        ++m_impl->openContainerDepth;

        const int16_t parentZ = m_impl->containerScopeStack.empty() ? 0 : m_impl->containerScopeStack.back().zIndex;
        const int16_t effectiveZ = (desc.floating.attachTo != UIFloatingAttachTo::None)
            ? desc.floating.zIndex
            : parentZ;

        const UIElementId elemId{ decl.id.id };
        const bool isScroll = (desc.clip.horizontal || desc.clip.vertical);
        const bool isFloatingCapture = (desc.floating.attachTo != UIFloatingAttachTo::None &&
                                        desc.floating.pointerCapture == UIPointerCaptureMode::Capture);

        if (elemId.IsValid() && (isScroll || isFloatingCapture || desc.modal || desc.focusable || desc.interactive))
        {
            const UIElementId currentClipOwner = m_impl->clipOwnerStack.empty()
                ? UIElementId{}
                : m_impl->clipOwnerStack.back();

            m_impl->pendingHitRegions.push_back(UIHitRegion{
                elemId,
                {},
                {},
                effectiveZ,
                currentClipOwner.IsValid(),
                desc.focusable,
                desc.interactive,
                isScroll,
                desc.floating.pointerCapture != UIPointerCaptureMode::Passthrough || desc.modal || desc.interactive,
                desc.modal
            });
            m_impl->pendingClipOwners.push_back(currentClipOwner);
        }

        const bool pushClip = isScroll && elemId.IsValid();
        m_impl->containerScopeStack.push_back(UIBuilderImpl::ContainerScopeState{ effectiveZ, pushClip });
        if (pushClip)
            m_impl->clipOwnerStack.push_back(elemId);

        return UIScope(this, elemId);
    }

    void UIBuilder::EndContainer()
    {
        if (m_impl && m_impl->openContainerDepth > 0)
        {
            --m_impl->openContainerDepth;
            if (!m_impl->containerScopeStack.empty())
            {
                if (m_impl->containerScopeStack.back().pushedClip && !m_impl->clipOwnerStack.empty())
                    m_impl->clipOwnerStack.pop_back();
                m_impl->containerScopeStack.pop_back();
            }
            Clay__CloseElement();
        }
    }

    UIScope UIBuilder::Row(std::string_view key, UISizing sizing, uint16_t gap, UIPadding padding)
    {
        UIContainerDesc desc{};
        desc.key = key;
        desc.direction = UILayoutDirection::LeftToRight;
        desc.sizing = sizing;
        desc.gap = gap;
        desc.padding = padding;
        return BeginContainer(desc);
    }

    UIScope UIBuilder::Column(std::string_view key, UISizing sizing, uint16_t gap, UIPadding padding)
    {
        UIContainerDesc desc{};
        desc.key = key;
        desc.direction = UILayoutDirection::TopToBottom;
        desc.sizing = sizing;
        desc.gap = gap;
        desc.padding = padding;
        return BeginContainer(desc);
    }

    void UIBuilder::Text(std::string_view text, const UITextStyle& style)
    {
        if (!m_impl)
            return;

        const Clay_String clayStr = m_impl->arena.StoreString(text);
        Clay_TextElementConfig cfg{};
        cfg.textColor = ToClayColor(style.color);
        cfg.fontId = style.fontId.value;
        cfg.fontSize = style.fontSize;
        cfg.letterSpacing = style.letterSpacing;
        cfg.lineHeight = style.lineHeight;
        cfg.wrapMode = ToClayWrapMode(style.wrapMode);
        cfg.textAlignment = ToClayTextAlign(style.align);

        Clay__OpenTextElement(clayStr, Clay__StoreTextElementConfig(cfg));
    }

    void UIBuilder::Image(const UIImageStyle& style, const UISizing& sizing, std::string_view key, uint32_t keyIndex)
    {
        if (!m_impl)
            return;

        TextureHandle tex{};
        if (m_impl->images && style.image.IsValid())
        {
            auto it = m_impl->images->find(style.image.value);
            if (it != m_impl->images->end())
                tex = it->second.texture;
        }

        auto* payload = static_cast<UIImageDrawPayload*>(
            m_impl->arena.Allocate(sizeof(UIImageDrawPayload), alignof(UIImageDrawPayload)));
        new (payload) UIImageDrawPayload{
            tex,
            style.tint,
            style.u0,
            style.v0,
            style.u1,
            style.v1
        };

        UIContainerDesc desc{};
        desc.key = key;
        desc.keyIndex = keyIndex;
        desc.sizing = sizing;
        desc.cornerRadius = style.cornerRadius;

        Clay_ElementDeclaration decl{};
        PopulateClayDecl(decl, desc, m_impl);
        decl.image.imageData = payload;
        decl.backgroundColor = ToClayColor(style.tint);

        Clay__OpenElement();
        Clay__ConfigureOpenElementPtr(&decl);
        Clay__CloseElement();
    }

    bool UIBuilder::Button(const UIButtonDesc& desc)
    {
        if (!m_impl)
            return false;

        const UIElementId id = MakeId(desc.key, desc.keyIndex);
        const bool hovered = !desc.disabled && IsHovered(id);
        const bool pressed = !desc.disabled && IsPressed(id);
        const bool focused = !desc.disabled && IsFocused(id);

        UIContainerDesc cdesc{};
        cdesc.id = id;
        cdesc.sizing = desc.sizing;
        cdesc.padding = desc.padding;
        cdesc.alignX = UIAlignX::Center;
        cdesc.alignY = UIAlignY::Center;
        cdesc.cornerRadius = desc.cornerRadius;
        cdesc.backgroundColor = pressed ? desc.pressedColor : (hovered ? desc.hoverColor : desc.backgroundColor);
        cdesc.focusable = !desc.disabled && id.IsValid();
        cdesc.interactive = !desc.disabled && id.IsValid();
        if (focused)
            cdesc.border = UIBorderConfig::Outside(2, desc.focusBorderColor);

        {
            UIScope scope = BeginContainer(cdesc);
            if (!desc.label.empty())
                Text(desc.label, desc.textStyle);
        }

        return !desc.disabled && WasActivated(id);
    }

    void UIBuilder::Custom(const UIContainerDesc& desc, UICustomDrawFn fn,
                           const void* payload, size_t payloadSize, size_t payloadAlign)
    {
        if (!m_impl || !fn)
            return;

        void* copiedPayload = nullptr;
        if (payload && payloadSize > 0)
        {
            copiedPayload = m_impl->arena.Allocate(payloadSize, payloadAlign);
            std::memcpy(copiedPayload, payload, payloadSize);
        }

        auto* record = static_cast<UICustomPayloadRecord*>(
            m_impl->arena.Allocate(sizeof(UICustomPayloadRecord), alignof(UICustomPayloadRecord)));
        new (record) UICustomPayloadRecord{ fn, copiedPayload };

        Clay_ElementDeclaration decl{};
        PopulateClayDecl(decl, desc, m_impl);
        decl.custom.customData = record;

        Clay__OpenElement();
        Clay__ConfigureOpenElementPtr(&decl);
        Clay__CloseElement();
    }

    bool UIBuilder::IsHovered(UIElementId id) const noexcept
    {
        return m_impl && id.IsValid() && m_impl->hoveredId == id;
    }

    bool UIBuilder::IsFocused(UIElementId id) const noexcept
    {
        return m_impl && id.IsValid() && m_impl->focusedId == id;
    }

    bool UIBuilder::IsPressed(UIElementId id) const noexcept
    {
        return m_impl && id.IsValid() && m_impl->pressedId == id;
    }

    bool UIBuilder::WasActivated(UIElementId id) const noexcept
    {
        return m_impl && id.IsValid() && m_impl->activatedId == id;
    }

    bool UIBuilder::WasModalDismissed() const noexcept
    {
        return m_impl && m_impl->modalDismissed;
    }

    float UIBuilder::GetLayoutWidth() const noexcept
    {
        return m_impl ? m_impl->layoutWidth : 0.0f;
    }

    float UIBuilder::GetLayoutHeight() const noexcept
    {
        return m_impl ? m_impl->layoutHeight : 0.0f;
    }
}
