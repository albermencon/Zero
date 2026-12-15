#pragma once
#include <Engine/UI/UIFrame.h>
#include <Engine/UI/UITypes.h>
#include <Engine/UI/UIBuilder.h>
#include "UI/UIFontSystem.h"
#include "clay.h"
#include <vector>

namespace Zero
{
    class UIFontSystem;

    class UIGeometryEncoder
    {
    public:
        void Encode(const Clay_RenderCommandArray& commands,
                    float layoutWidth, float layoutHeight,
                    uint32_t fbWidth, uint32_t fbHeight,
                    uint64_t surfaceRevision, uint64_t layoutGeneration,
                    UIFontSystem* fontSystem,
                    UIFrame& outFrame);

        void AddTriangle(UIVec2 p0, UIVec2 p1, UIVec2 p2, UIColor color,
                         UIVec2 uv0, UIVec2 uv1, UIVec2 uv2, TextureHandle texture = {});
        void AddQuad(UIVec2 p0, UIVec2 p1, UIVec2 p2, UIVec2 p3, UIColor color,
                     UIVec2 uv0, UIVec2 uv1, UIVec2 uv2, UIVec2 uv3, TextureHandle texture = {});
        void AddFilledRect(const UIRect& rect, UIColor color, UICornerRadius radius = {}, TextureHandle texture = {},
                           float u0 = 0.0f, float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f);
        void AddLine(UIVec2 a, UIVec2 b, float thickness, UIColor color);

        [[nodiscard]] size_t GlyphRunScratchCapacity() const noexcept { return m_glyphRunScratch.quads.capacity(); }

    private:
        void PushScissor(const Clay_BoundingBox& bb, bool clipH, bool clipV);
        void PopScissor();
        [[nodiscard]] bool IsClipEmpty() const noexcept;

        void EmitBorder(const Clay_BoundingBox& bb, const Clay_BorderRenderData& border);
        void EmitText(const Clay_BoundingBox& bb, const Clay_TextRenderData& text, UIFontSystem* fontSystem);
        void AppendBatchRange(uint32_t startIndex, uint32_t indexCount, TextureHandle texture);
        void TrackTexture(TextureHandle texture);

        UIFrame* m_outFrame = nullptr;
        float m_scaleX = 1.0f;
        float m_scaleY = 1.0f;
        float m_effectiveScale = 1.0f;
        uint32_t m_fbWidth = 0;
        uint32_t m_fbHeight = 0;
        std::vector<UIScissorRect> m_clipStack;
        std::vector<UIVec2> m_scratchOuter;
        std::vector<UIVec2> m_scratchInner;
        UIGlyphRun m_glyphRunScratch;
    };
}
