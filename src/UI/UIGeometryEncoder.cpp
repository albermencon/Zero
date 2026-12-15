#include "pch.h"
#include "UI/UIGeometryEncoder.h"
#include "UI/ClayBackend.h"
#include "UI/UIFontSystem.h"
#include <Engine/Log.h>
#include <algorithm>
#include <cmath>

namespace Zero
{
    namespace
    {
        constexpr float kPi = 3.14159265358979323846f;
        constexpr float kHalfPi = kPi * 0.5f;

        [[nodiscard]] inline UIVertex MakeVertex(float x, float y, float u, float v, UIColor c) noexcept
        {
            return UIVertex{ x, y, u, v, c.r, c.g, c.b, c.a };
        }

        struct ClampedRadii
        {
            float tl = 0.0f;
            float tr = 0.0f;
            float br = 0.0f;
            float bl = 0.0f;
        };

        [[nodiscard]] ClampedRadii ClampCornerRadii(const UICornerRadius& r, float w, float h) noexcept
        {
            ClampedRadii out{
                std::max(0.0f, r.topLeft),
                std::max(0.0f, r.topRight),
                std::max(0.0f, r.bottomRight),
                std::max(0.0f, r.bottomLeft)
            };

            if (w <= 0.0f || h <= 0.0f)
                return {};

            float scale = 1.0f;
            const auto checkEdge = [&scale](float sum, float limit) {
                if (sum > limit && sum > 0.0f)
                    scale = std::min(scale, limit / sum);
            };
            checkEdge(out.tl + out.tr, w);
            checkEdge(out.bl + out.br, w);
            checkEdge(out.tl + out.bl, h);
            checkEdge(out.tr + out.br, h);

            if (scale < 1.0f)
            {
                out.tl *= scale;
                out.tr *= scale;
                out.br *= scale;
                out.bl *= scale;
            }
            return out;
        }

        [[nodiscard]] uint32_t ComputeCornerSegments(float radiusLogical, float effectiveScale) noexcept
        {
            const float radiusPx = radiusLogical * std::max(1.0f, effectiveScale);
            if (radiusPx <= 0.5f)
                return 1;
            constexpr float kMaxErrorPx = 0.35f;
            const float ratio = std::clamp(1.0f - (kMaxErrorPx / radiusPx), -1.0f, 1.0f);
            const float stepAngle = 2.0f * std::acos(ratio);
            if (stepAngle <= 0.01f)
                return 24;
            const uint32_t segs = static_cast<uint32_t>(std::ceil(kHalfPi / stepAngle));
            return std::clamp(segs, 4u, 24u);
        }

        void AppendArcPoints(std::vector<UIVec2>& out, float cx, float cy, float rx, float ry,
                             float startAngle, float endAngle, uint32_t segments)
        {
            if (rx <= 0.0f && ry <= 0.0f)
            {
                out.push_back({ cx, cy });
                return;
            }
            for (uint32_t i = 0; i <= segments; ++i)
            {
                const float t = static_cast<float>(i) / static_cast<float>(segments);
                const float a = startAngle + (endAngle - startAngle) * t;
                out.push_back({ cx + std::cos(a) * rx, cy + std::sin(a) * ry });
            }
        }
    }

    void UICustomDrawCtx::AddTriangle(UIVec2 p0, UIVec2 p1, UIVec2 p2, UIColor color,
                                      UIVec2 uv0, UIVec2 uv1, UIVec2 uv2)
    {
        if (m_state)
            static_cast<UIGeometryEncoder*>(m_state)->AddTriangle(p0, p1, p2, color, uv0, uv1, uv2);
    }

    void UICustomDrawCtx::AddQuad(UIVec2 p0, UIVec2 p1, UIVec2 p2, UIVec2 p3, UIColor color,
                                  UIVec2 uv0, UIVec2 uv1, UIVec2 uv2, UIVec2 uv3)
    {
        if (m_state)
            static_cast<UIGeometryEncoder*>(m_state)->AddQuad(p0, p1, p2, p3, color, uv0, uv1, uv2, uv3);
    }

    void UICustomDrawCtx::AddRect(const UIRect& rect, UIColor color, UICornerRadius radius)
    {
        if (m_state)
            static_cast<UIGeometryEncoder*>(m_state)->AddFilledRect(rect, color, radius);
    }

    void UICustomDrawCtx::AddLine(UIVec2 a, UIVec2 b, float thickness, UIColor color)
    {
        if (m_state)
            static_cast<UIGeometryEncoder*>(m_state)->AddLine(a, b, thickness, color);
    }

    void UIGeometryEncoder::Encode(const Clay_RenderCommandArray& commands,
                                   float layoutWidth, float layoutHeight,
                                   uint32_t fbWidth, uint32_t fbHeight,
                                   uint64_t surfaceRevision, uint64_t layoutGeneration,
                                   UIFontSystem* fontSystem,
                                   UIFrame& outFrame)
    {
        outFrame.Reset();

        if (layoutWidth <= 0.0f || layoutHeight <= 0.0f || fbWidth == 0 || fbHeight == 0)
            return;

        outFrame.layoutWidth = layoutWidth;
        outFrame.layoutHeight = layoutHeight;
        outFrame.framebufferWidth = fbWidth;
        outFrame.framebufferHeight = fbHeight;
        outFrame.surfaceRevision = surfaceRevision;
        outFrame.layoutGeneration = layoutGeneration;

        m_outFrame = &outFrame;
        m_fbWidth = fbWidth;
        m_fbHeight = fbHeight;
        m_scaleX = static_cast<float>(fbWidth) / layoutWidth;
        m_scaleY = static_cast<float>(fbHeight) / layoutHeight;
        m_effectiveScale = std::max(m_scaleX, m_scaleY);

        m_clipStack.clear();
        m_clipStack.push_back(UIScissorRect{ 0, 0, fbWidth, fbHeight });

        for (int32_t i = 0; i < commands.length; ++i)
        {
            const Clay_RenderCommand& cmd = commands.internalArray[i];
            const Clay_BoundingBox& bb = cmd.boundingBox;

            switch (cmd.commandType)
            {
            case CLAY_RENDER_COMMAND_TYPE_NONE:
                break;

            case CLAY_RENDER_COMMAND_TYPE_RECTANGLE:
            {
                const auto& rectData = cmd.renderData.rectangle;
                const UIColor color = FromClayColor(rectData.backgroundColor);
                const UICornerRadius cr{
                    rectData.cornerRadius.topLeft,
                    rectData.cornerRadius.topRight,
                    rectData.cornerRadius.bottomLeft,
                    rectData.cornerRadius.bottomRight
                };
                AddFilledRect({ bb.x, bb.y, bb.width, bb.height }, color, cr);
                break;
            }

            case CLAY_RENDER_COMMAND_TYPE_BORDER:
                EmitBorder(bb, cmd.renderData.border);
                break;

            case CLAY_RENDER_COMMAND_TYPE_IMAGE:
            {
                const auto& imgData = cmd.renderData.image;
                const UICornerRadius cr{
                    imgData.cornerRadius.topLeft,
                    imgData.cornerRadius.topRight,
                    imgData.cornerRadius.bottomLeft,
                    imgData.cornerRadius.bottomRight
                };

                if (imgData.imageData)
                {
                    const auto* payload = static_cast<const UIImageDrawPayload*>(imgData.imageData);
                    AddFilledRect({ bb.x, bb.y, bb.width, bb.height },
                                  payload->tint, cr, payload->texture,
                                  payload->u0, payload->v0, payload->u1, payload->v1);
                }
                else
                {
                    // Missing image diagnostic color when unbound
                    const UIColor tint = imgData.backgroundColor.a > 0.0f
                        ? FromClayColor(imgData.backgroundColor)
                        : UIColor::RGBA(255, 0, 255, 255);
                    AddFilledRect({ bb.x, bb.y, bb.width, bb.height }, tint, cr);
                }
                break;
            }

            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_START:
                PushScissor(bb, cmd.renderData.clip.horizontal, cmd.renderData.clip.vertical);
                break;

            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_END:
                PopScissor();
                break;

            case CLAY_RENDER_COMMAND_TYPE_CUSTOM:
            {
                const auto* rec = static_cast<const UICustomPayloadRecord*>(cmd.renderData.custom.customData);
                if (rec && rec->fn && !IsClipEmpty())
                {
                    UICustomDrawCtx ctx(this);
                    rec->fn(ctx, UIRect{ bb.x, bb.y, bb.width, bb.height },
                            FromClayColor(cmd.renderData.custom.backgroundColor),
                            rec->payload);
                }
                break;
            }

            case CLAY_RENDER_COMMAND_TYPE_TEXT:
                EmitText(bb, cmd.renderData.text, fontSystem);
                break;

            default:
                ZERO_CORE_WARN("Unknown Clay render command type: {0}", static_cast<int>(cmd.commandType));
                break;
            }
        }

        m_clipStack.clear();
        m_outFrame = nullptr;
    }

    void UIGeometryEncoder::PushScissor(const Clay_BoundingBox& bb, bool clipH, bool clipV)
    {
        const UIScissorRect& parent = m_clipStack.back();
        if (parent.width == 0 || parent.height == 0)
        {
            m_clipStack.push_back(UIScissorRect{ 0, 0, 0, 0 });
            return;
        }

        int32_t x0 = parent.x;
        int32_t x1 = parent.x + static_cast<int32_t>(parent.width);
        int32_t y0 = parent.y;
        int32_t y1 = parent.y + static_cast<int32_t>(parent.height);

        if (clipH)
        {
            const int32_t rx0 = static_cast<int32_t>(std::floor(bb.x * m_scaleX));
            const int32_t rx1 = static_cast<int32_t>(std::ceil((bb.x + bb.width) * m_scaleX));
            x0 = std::max(x0, rx0);
            x1 = std::min(x1, rx1);
        }

        if (clipV)
        {
            const int32_t ry0 = static_cast<int32_t>(std::floor(bb.y * m_scaleY));
            const int32_t ry1 = static_cast<int32_t>(std::ceil((bb.y + bb.height) * m_scaleY));
            y0 = std::max(y0, ry0);
            y1 = std::min(y1, ry1);
        }

        x0 = std::max<int32_t>(0, x0);
        y0 = std::max<int32_t>(0, y0);
        x1 = std::min<int32_t>(static_cast<int32_t>(m_fbWidth), x1);
        y1 = std::min<int32_t>(static_cast<int32_t>(m_fbHeight), y1);

        if (x1 <= x0 || y1 <= y0)
        {
            m_clipStack.push_back(UIScissorRect{ 0, 0, 0, 0 });
        }
        else
        {
            m_clipStack.push_back(UIScissorRect{
                x0, y0,
                static_cast<uint32_t>(x1 - x0),
                static_cast<uint32_t>(y1 - y0)
            });
        }
    }

    void UIGeometryEncoder::PopScissor()
    {
        if (m_clipStack.size() > 1)
            m_clipStack.pop_back();
    }

    bool UIGeometryEncoder::IsClipEmpty() const noexcept
    {
        if (m_clipStack.empty())
            return true;
        const UIScissorRect& top = m_clipStack.back();
        return top.width == 0 || top.height == 0;
    }

    void UIGeometryEncoder::TrackTexture(TextureHandle texture)
    {
        if (!texture.IsValid() || !m_outFrame)
            return;

        for (const TextureHandle& existing : m_outFrame->referencedTextures)
        {
            if (existing == texture)
                return;
        }
        m_outFrame->referencedTextures.push_back(texture);
    }

    void UIGeometryEncoder::AppendBatchRange(uint32_t startIndex, uint32_t indexCount, TextureHandle texture)
    {
        if (!m_outFrame || indexCount == 0 || IsClipEmpty())
            return;

        TrackTexture(texture);
        const UIScissorRect& clip = m_clipStack.back();

        if (!m_outFrame->batches.empty())
        {
            UIBatch& back = m_outFrame->batches.back();
            if (back.texture == texture &&
                back.clipRect == clip &&
                back.firstIndex + back.indexCount == startIndex)
            {
                back.indexCount += indexCount;
                return;
            }
        }

        m_outFrame->batches.push_back(UIBatch{ startIndex, indexCount, texture, clip });
    }

    void UIGeometryEncoder::AddTriangle(UIVec2 p0, UIVec2 p1, UIVec2 p2, UIColor color,
                                        UIVec2 uv0, UIVec2 uv1, UIVec2 uv2, TextureHandle texture)
    {
        if (!m_outFrame || color.a == 0 || IsClipEmpty())
            return;

        const uint32_t baseVertex = static_cast<uint32_t>(m_outFrame->vertices.size());
        const uint32_t startIndex = static_cast<uint32_t>(m_outFrame->indices.size());

        m_outFrame->vertices.push_back(MakeVertex(p0.x, p0.y, uv0.x, uv0.y, color));
        m_outFrame->vertices.push_back(MakeVertex(p1.x, p1.y, uv1.x, uv1.y, color));
        m_outFrame->vertices.push_back(MakeVertex(p2.x, p2.y, uv2.x, uv2.y, color));

        m_outFrame->indices.push_back(baseVertex + 0);
        m_outFrame->indices.push_back(baseVertex + 1);
        m_outFrame->indices.push_back(baseVertex + 2);

        AppendBatchRange(startIndex, 3, texture);
    }

    void UIGeometryEncoder::AddQuad(UIVec2 p0, UIVec2 p1, UIVec2 p2, UIVec2 p3, UIColor color,
                                    UIVec2 uv0, UIVec2 uv1, UIVec2 uv2, UIVec2 uv3, TextureHandle texture)
    {
        if (!m_outFrame || color.a == 0 || IsClipEmpty())
            return;

        const uint32_t baseVertex = static_cast<uint32_t>(m_outFrame->vertices.size());
        const uint32_t startIndex = static_cast<uint32_t>(m_outFrame->indices.size());

        m_outFrame->vertices.push_back(MakeVertex(p0.x, p0.y, uv0.x, uv0.y, color));
        m_outFrame->vertices.push_back(MakeVertex(p1.x, p1.y, uv1.x, uv1.y, color));
        m_outFrame->vertices.push_back(MakeVertex(p2.x, p2.y, uv2.x, uv2.y, color));
        m_outFrame->vertices.push_back(MakeVertex(p3.x, p3.y, uv3.x, uv3.y, color));

        m_outFrame->indices.push_back(baseVertex + 0);
        m_outFrame->indices.push_back(baseVertex + 1);
        m_outFrame->indices.push_back(baseVertex + 2);
        m_outFrame->indices.push_back(baseVertex + 0);
        m_outFrame->indices.push_back(baseVertex + 2);
        m_outFrame->indices.push_back(baseVertex + 3);

        AppendBatchRange(startIndex, 6, texture);
    }

    void UIGeometryEncoder::AddFilledRect(const UIRect& rect, UIColor color, UICornerRadius radius,
                                          TextureHandle texture,
                                          float u0, float v0, float u1, float v1)
    {
        if (!m_outFrame || color.a == 0 || rect.width <= 0.0f || rect.height <= 0.0f || IsClipEmpty())
            return;

        const ClampedRadii cr = ClampCornerRadii(radius, rect.width, rect.height);
        const float maxR = std::max({ cr.tl, cr.tr, cr.br, cr.bl });
        if (maxR <= 0.0f || maxR * m_effectiveScale <= 0.25f)
        {
            AddQuad(
                { rect.x, rect.y },
                { rect.x + rect.width, rect.y },
                { rect.x + rect.width, rect.y + rect.height },
                { rect.x, rect.y + rect.height },
                color,
                { u0, v0 }, { u1, v0 }, { u1, v1 }, { u0, v1 },
                texture
            );
            return;
        }

        // Inset solid core by ~0.5 framebuffer pixels for smooth edge coverage without leaking outside bounds.
        const float feather = 0.5f / std::max(1.0f, m_effectiveScale);
        const bool useAA = (rect.width > feather * 3.0f) && (rect.height > feather * 3.0f);

        m_scratchOuter.clear();
        const float x0 = rect.x;
        const float y0 = rect.y;
        const float x1 = rect.x + rect.width;
        const float y1 = rect.y + rect.height;

        const uint32_t segTL = ComputeCornerSegments(cr.tl, m_effectiveScale);
        const uint32_t segTR = ComputeCornerSegments(cr.tr, m_effectiveScale);
        const uint32_t segBR = ComputeCornerSegments(cr.br, m_effectiveScale);
        const uint32_t segBL = ComputeCornerSegments(cr.bl, m_effectiveScale);

        AppendArcPoints(m_scratchOuter, x0 + cr.tl, y0 + cr.tl, cr.tl, cr.tl, kPi, kPi + kHalfPi, segTL);
        AppendArcPoints(m_scratchOuter, x1 - cr.tr, y0 + cr.tr, cr.tr, cr.tr, -kHalfPi, 0.0f, segTR);
        AppendArcPoints(m_scratchOuter, x1 - cr.br, y1 - cr.br, cr.br, cr.br, 0.0f, kHalfPi, segBR);
        AppendArcPoints(m_scratchOuter, x0 + cr.bl, y1 - cr.bl, cr.bl, cr.bl, kHalfPi, kPi, segBL);

        const uint32_t n = static_cast<uint32_t>(m_scratchOuter.size());
        if (n < 3)
            return;

        auto uvForPoint = [&](UIVec2 p) -> UIVec2 {
            const float tx = (p.x - x0) / rect.width;
            const float ty = (p.y - y0) / rect.height;
            return { u0 + (u1 - u0) * tx, v0 + (v1 - v0) * ty };
        };

        const uint32_t baseVertex = static_cast<uint32_t>(m_outFrame->vertices.size());
        const uint32_t startIndex = static_cast<uint32_t>(m_outFrame->indices.size());

        const UIVec2 center{ x0 + rect.width * 0.5f, y0 + rect.height * 0.5f };
        const UIVec2 centerUv = uvForPoint(center);

        if (!useAA)
        {
            m_outFrame->vertices.push_back(MakeVertex(center.x, center.y, centerUv.x, centerUv.y, color));
            for (const UIVec2& pt : m_scratchOuter)
            {
                const UIVec2 uv = uvForPoint(pt);
                m_outFrame->vertices.push_back(MakeVertex(pt.x, pt.y, uv.x, uv.y, color));
            }
            for (uint32_t i = 0; i < n; ++i)
            {
                const uint32_t next = (i + 1) % n;
                m_outFrame->indices.push_back(baseVertex);
                m_outFrame->indices.push_back(baseVertex + 1 + i);
                m_outFrame->indices.push_back(baseVertex + 1 + next);
            }
        }
        else
        {
            m_scratchInner.clear();
            const float ix0 = x0 + feather;
            const float iy0 = y0 + feather;
            const float ix1 = x1 - feather;
            const float iy1 = y1 - feather;
            const float itl = std::max(0.0f, cr.tl - feather);
            const float itr = std::max(0.0f, cr.tr - feather);
            const float ibr = std::max(0.0f, cr.br - feather);
            const float ibl = std::max(0.0f, cr.bl - feather);

            AppendArcPoints(m_scratchInner, ix0 + itl, iy0 + itl, itl, itl, kPi, kPi + kHalfPi, segTL);
            AppendArcPoints(m_scratchInner, ix1 - itr, iy0 + itr, itr, itr, -kHalfPi, 0.0f, segTR);
            AppendArcPoints(m_scratchInner, ix1 - ibr, iy1 - ibr, ibr, ibr, 0.0f, kHalfPi, segBR);
            AppendArcPoints(m_scratchInner, ix0 + ibl, iy1 - ibl, ibl, ibl, kHalfPi, kPi, segBL);

            const UIColor edgeColor{ color.r, color.g, color.b, 0 };

            m_outFrame->vertices.push_back(MakeVertex(center.x, center.y, centerUv.x, centerUv.y, color));
            for (uint32_t i = 0; i < n; ++i)
            {
                const UIVec2 uvIn = uvForPoint(m_scratchInner[i]);
                m_outFrame->vertices.push_back(MakeVertex(m_scratchInner[i].x, m_scratchInner[i].y, uvIn.x, uvIn.y, color));
            }
            for (uint32_t i = 0; i < n; ++i)
            {
                const UIVec2 uvOut = uvForPoint(m_scratchOuter[i]);
                m_outFrame->vertices.push_back(MakeVertex(m_scratchOuter[i].x, m_scratchOuter[i].y, uvOut.x, uvOut.y, edgeColor));
            }

            const uint32_t innerBase = baseVertex + 1;
            const uint32_t outerBase = baseVertex + 1 + n;

            for (uint32_t i = 0; i < n; ++i)
            {
                const uint32_t next = (i + 1) % n;
                // Center fan
                m_outFrame->indices.push_back(baseVertex);
                m_outFrame->indices.push_back(innerBase + i);
                m_outFrame->indices.push_back(innerBase + next);

                // Anti-aliased perimeter fringe
                m_outFrame->indices.push_back(innerBase + i);
                m_outFrame->indices.push_back(outerBase + i);
                m_outFrame->indices.push_back(outerBase + next);

                m_outFrame->indices.push_back(innerBase + i);
                m_outFrame->indices.push_back(outerBase + next);
                m_outFrame->indices.push_back(innerBase + next);
            }
        }

        const uint32_t addedIndices = static_cast<uint32_t>(m_outFrame->indices.size()) - startIndex;
        AppendBatchRange(startIndex, addedIndices, texture);
    }

    void UIGeometryEncoder::AddLine(UIVec2 a, UIVec2 b, float thickness, UIColor color)
    {
        if (!m_outFrame || color.a == 0 || thickness <= 0.0f || IsClipEmpty())
            return;

        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float lenSq = dx * dx + dy * dy;
        if (lenSq <= 1e-8f)
            return;

        const float invLen = 1.0f / std::sqrt(lenSq);
        const float nx = -dy * invLen * (thickness * 0.5f);
        const float ny = dx * invLen * (thickness * 0.5f);

        AddQuad(
            { a.x + nx, a.y + ny },
            { b.x + nx, b.y + ny },
            { b.x - nx, b.y - ny },
            { a.x - nx, a.y - ny },
            color,
            { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f }
        );
    }

    void UIGeometryEncoder::EmitBorder(const Clay_BoundingBox& bb, const Clay_BorderRenderData& border)
    {
        if (!m_outFrame || bb.width <= 0.0f || bb.height <= 0.0f || IsClipEmpty())
            return;

        const UIColor color = FromClayColor(border.color);
        if (color.a == 0)
            return;

        float left = static_cast<float>(border.width.left);
        float right = static_cast<float>(border.width.right);
        float top = static_cast<float>(border.width.top);
        float bottom = static_cast<float>(border.width.bottom);

        if (left <= 0.0f && right <= 0.0f && top <= 0.0f && bottom <= 0.0f)
            return;

        if (left + right > bb.width && (left + right) > 0.0f)
        {
            const float s = bb.width / (left + right);
            left *= s;
            right *= s;
        }
        if (top + bottom > bb.height && (top + bottom) > 0.0f)
        {
            const float s = bb.height / (top + bottom);
            top *= s;
            bottom *= s;
        }

        const UICornerRadius rawRadius{
            border.cornerRadius.topLeft,
            border.cornerRadius.topRight,
            border.cornerRadius.bottomLeft,
            border.cornerRadius.bottomRight
        };
        const ClampedRadii cr = ClampCornerRadii(rawRadius, bb.width, bb.height);
        const float maxR = std::max({ cr.tl, cr.tr, cr.br, cr.bl });

        if (maxR <= 0.0f || maxR * m_effectiveScale <= 0.25f)
        {
            if (top > 0.0f)
                AddFilledRect({ bb.x, bb.y, bb.width, top }, color);
            if (bottom > 0.0f)
                AddFilledRect({ bb.x, bb.y + bb.height - bottom, bb.width, bottom }, color);

            const float innerH = bb.height - top - bottom;
            if (innerH > 0.0f)
            {
                if (left > 0.0f)
                    AddFilledRect({ bb.x, bb.y + top, left, innerH }, color);
                if (right > 0.0f)
                    AddFilledRect({ bb.x + bb.width - right, bb.y + top, right, innerH }, color);
            }
            return;
        }

        m_scratchOuter.clear();
        m_scratchInner.clear();

        const float x0 = bb.x;
        const float y0 = bb.y;
        const float x1 = bb.x + bb.width;
        const float y1 = bb.y + bb.height;

        const float ix0 = x0 + left;
        const float iy0 = y0 + top;
        const float ix1 = x1 - right;
        const float iy1 = y1 - bottom;

        const uint32_t segTL = ComputeCornerSegments(cr.tl, m_effectiveScale);
        const uint32_t segTR = ComputeCornerSegments(cr.tr, m_effectiveScale);
        const uint32_t segBR = ComputeCornerSegments(cr.br, m_effectiveScale);
        const uint32_t segBL = ComputeCornerSegments(cr.bl, m_effectiveScale);

        AppendArcPoints(m_scratchOuter, x0 + cr.tl, y0 + cr.tl, cr.tl, cr.tl, kPi, kPi + kHalfPi, segTL);
        AppendArcPoints(m_scratchOuter, x1 - cr.tr, y0 + cr.tr, cr.tr, cr.tr, -kHalfPi, 0.0f, segTR);
        AppendArcPoints(m_scratchOuter, x1 - cr.br, y1 - cr.br, cr.br, cr.br, 0.0f, kHalfPi, segBR);
        AppendArcPoints(m_scratchOuter, x0 + cr.bl, y1 - cr.bl, cr.bl, cr.bl, kHalfPi, kPi, segBL);

        const float innerMaxW = std::max(0.0f, ix1 - ix0);
        const float innerMaxH = std::max(0.0f, iy1 - iy0);

        auto innerCorner = [&](float r, float bx, float by) -> UIVec2 {
            float rx = std::max(0.0f, r - bx);
            float ry = std::max(0.0f, r - by);
            rx = std::min(rx, innerMaxW * 0.5f);
            ry = std::min(ry, innerMaxH * 0.5f);
            return { rx, ry };
        };

        const UIVec2 irTL = innerCorner(cr.tl, left, top);
        const UIVec2 irTR = innerCorner(cr.tr, right, top);
        const UIVec2 irBR = innerCorner(cr.br, right, bottom);
        const UIVec2 irBL = innerCorner(cr.bl, left, bottom);

        AppendArcPoints(m_scratchInner, ix0 + irTL.x, iy0 + irTL.y, irTL.x, irTL.y, kPi, kPi + kHalfPi, segTL);
        AppendArcPoints(m_scratchInner, ix1 - irTR.x, iy0 + irTR.y, irTR.x, irTR.y, -kHalfPi, 0.0f, segTR);
        AppendArcPoints(m_scratchInner, ix1 - irBR.x, iy1 - irBR.y, irBR.x, irBR.y, 0.0f, kHalfPi, segBR);
        AppendArcPoints(m_scratchInner, ix0 + irBL.x, iy1 - irBL.y, irBL.x, irBL.y, kHalfPi, kPi, segBL);

        const uint32_t n = static_cast<uint32_t>(m_scratchOuter.size());
        if (n < 3 || m_scratchInner.size() != n)
            return;

        const uint32_t baseVertex = static_cast<uint32_t>(m_outFrame->vertices.size());
        const uint32_t startIndex = static_cast<uint32_t>(m_outFrame->indices.size());

        for (uint32_t i = 0; i < n; ++i)
            m_outFrame->vertices.push_back(MakeVertex(m_scratchOuter[i].x, m_scratchOuter[i].y, 0.0f, 0.0f, color));
        for (uint32_t i = 0; i < n; ++i)
            m_outFrame->vertices.push_back(MakeVertex(m_scratchInner[i].x, m_scratchInner[i].y, 0.0f, 0.0f, color));

        const uint32_t innerBase = baseVertex + n;
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t next = (i + 1) % n;
            m_outFrame->indices.push_back(baseVertex + i);
            m_outFrame->indices.push_back(baseVertex + next);
            m_outFrame->indices.push_back(innerBase + next);

            m_outFrame->indices.push_back(baseVertex + i);
            m_outFrame->indices.push_back(innerBase + next);
            m_outFrame->indices.push_back(innerBase + i);
        }

        const uint32_t addedIndices = static_cast<uint32_t>(m_outFrame->indices.size()) - startIndex;
        AppendBatchRange(startIndex, addedIndices, TextureHandle{});
    }

    void UIGeometryEncoder::EmitText(const Clay_BoundingBox& bb, const Clay_TextRenderData& text, UIFontSystem* fontSystem)
    {
        if (!m_outFrame || !fontSystem || IsClipEmpty() ||
            !text.stringContents.chars || text.stringContents.length <= 0)
        {
            return;
        }

        const UIColor color = FromClayColor(text.textColor);
        if (color.a == 0)
            return;

        UITextStyle style{};
        style.color = color;
        style.fontId = UIFontId{ text.fontId };
        style.fontSize = text.fontSize > 0 ? text.fontSize : 16;
        style.letterSpacing = text.letterSpacing;
        style.lineHeight = text.lineHeight;

        const std::string_view slice(text.stringContents.chars, static_cast<size_t>(text.stringContents.length));
        fontSystem->BuildGlyphRun(slice, style, true, m_glyphRunScratch);

        for (const UIGlyphQuad& q : m_glyphRunScratch.quads)
        {
            if (q.width <= 0.0f || q.height <= 0.0f || !q.atlasTexture.IsValid())
                continue;

            const float x0 = bb.x + q.x;
            const float y0 = bb.y + q.y;
            const float x1 = x0 + q.width;
            const float y1 = y0 + q.height;

            AddQuad(
                { x0, y0 },
                { x1, y0 },
                { x1, y1 },
                { x0, y1 },
                color,
                { q.u0, q.v0 },
                { q.u1, q.v0 },
                { q.u1, q.v1 },
                { q.u0, q.v1 },
                q.atlasTexture
            );
        }
    }
}
