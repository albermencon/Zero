#pragma once
#include <Engine/UI/UITypes.h>
#include <Engine/Graphics/ResourceHandle.h>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Zero
{
    struct UIGlyphQuad
    {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        float u0 = 0.0f;
        float v0 = 0.0f;
        float u1 = 1.0f;
        float v1 = 1.0f;
        TextureHandle atlasTexture{};
    };

    struct UIGlyphRun
    {
        std::vector<UIGlyphQuad> quads;
        float totalWidth = 0.0f;
        float ascent = 0.0f;
        float descent = 0.0f;
        float lineHeight = 0.0f;
    };

    struct UIFontSystemStats
    {
        uint32_t atlasPageCount = 0;
        uint64_t atlasMemoryBytes = 0;
        uint64_t glyphCacheHits = 0;
        uint64_t glyphCacheMisses = 0;
        uint32_t atlasEvictions = 0;
        uint32_t atlasExhaustions = 0;
        size_t logicalMetricCacheCount = 0;
        size_t atlasGlyphCacheCount = 0;
    };

    class UIFontSystem
    {
    public:
        UIFontSystem(uint32_t atlasPageWidth = 512, uint32_t atlasPageHeight = 512, uint64_t maxAtlasBytes = 16ull * 1024 * 1024);
        ~UIFontSystem();

        UIFontSystem(const UIFontSystem&) = delete;
        UIFontSystem& operator=(const UIFontSystem&) = delete;

        void PrewarmDefaultFont(uint16_t defaultSize = 16);

        [[nodiscard]] UIFontId LoadFontFromMemory(const void* data, size_t sizeBytes, std::string_view debugName = {});
        [[nodiscard]] UIFontId LoadFontFromFile(std::string_view path);
        bool AddFallbackFont(UIFontId primary, UIFontId fallback);

        void SetRasterScale(float rasterScale);
        [[nodiscard]] float GetRasterScale() const noexcept;
        void BeginFrame(uint64_t layoutGeneration);

        // Builds a positioned glyph run for a UTF-8 slice and font style.
        // When emitQuads == false (measurement mode), only advances/width/height are computed.
        // When emitQuads == true, glyphs are rasterized/cached into atlas pages and UIGlyphQuads are emitted.
        void BuildGlyphRun(std::string_view utf8Text,
                           const UITextStyle& style,
                           bool emitQuads,
                           UIGlyphRun& outRun);

        [[nodiscard]] UIFontSystemStats GetStats() const noexcept;
        [[nodiscard]] uint64_t GetFontStateRevision() const noexcept;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
