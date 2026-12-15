#include "pch.h"
#include "UI/UIFontSystem.h"
#include "Graphics/core/GraphicsCore.h"
#include <Engine/Graphics/RenderInterface.h>
#include <Engine/Graphics/RenderResources.h>
#include <Engine/Graphics/ImageDesc.h>
#include <Engine/Log.h>
#include "default_font_ttf.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace Zero
{
    namespace
    {
        [[nodiscard]] uint32_t DecodeUtf8Next(const char* data, size_t len, size_t& cursor) noexcept
        {
            if (cursor >= len)
                return 0;

            const uint8_t b0 = static_cast<uint8_t>(data[cursor]);
            if (b0 < 0x80u)
            {
                ++cursor;
                return b0;
            }

            if ((b0 & 0xE0u) == 0xC0u)
            {
                if (cursor + 1 >= len)
                {
                    ++cursor;
                    return 0xFFFDu;
                }
                const uint8_t b1 = static_cast<uint8_t>(data[cursor + 1]);
                if ((b1 & 0xC0u) != 0x80u)
                {
                    ++cursor;
                    return 0xFFFDu;
                }
                const uint32_t cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
                if (cp < 0x80u)
                {
                    cursor += 2;
                    return 0xFFFDu;
                }
                cursor += 2;
                return cp;
            }

            if ((b0 & 0xF0u) == 0xE0u)
            {
                if (cursor + 2 >= len)
                {
                    ++cursor;
                    return 0xFFFDu;
                }
                const uint8_t b1 = static_cast<uint8_t>(data[cursor + 1]);
                const uint8_t b2 = static_cast<uint8_t>(data[cursor + 2]);
                if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u)
                {
                    ++cursor;
                    return 0xFFFDu;
                }
                const uint32_t cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))
                {
                    cursor += 3;
                    return 0xFFFDu;
                }
                cursor += 3;
                return cp;
            }

            if ((b0 & 0xF8u) == 0xF0u)
            {
                if (cursor + 3 >= len)
                {
                    ++cursor;
                    return 0xFFFDu;
                }
                const uint8_t b1 = static_cast<uint8_t>(data[cursor + 1]);
                const uint8_t b2 = static_cast<uint8_t>(data[cursor + 2]);
                const uint8_t b3 = static_cast<uint8_t>(data[cursor + 3]);
                if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u)
                {
                    ++cursor;
                    return 0xFFFDu;
                }
                const uint32_t cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
                if (cp < 0x10000u || cp > 0x10FFFFu)
                {
                    cursor += 4;
                    return 0xFFFDu;
                }
                cursor += 4;
                return cp;
            }

            ++cursor;
            return 0xFFFDu;
        }

        struct FontFaceRecord
        {
            uint16_t fontId = 0;
            uint32_t faceVersion = 1;
            std::vector<uint8_t> ownedBytes;
            FT_Face ftFace = nullptr;
            std::vector<uint16_t> fallbackChain;
            std::string debugName;
        };

        struct LogicalMetricKey
        {
            uint16_t fontId = 0;
            uint32_t faceVersion = 0;
            uint32_t glyphIndex = 0;
            uint16_t fontSize = 0;

            bool operator==(const LogicalMetricKey& other) const noexcept = default;
        };

        struct LogicalMetricKeyHash
        {
            size_t operator()(const LogicalMetricKey& k) const noexcept
            {
                uint64_t h = (static_cast<uint64_t>(k.fontId) << 48) ^
                             (static_cast<uint64_t>(k.fontSize) << 32) ^
                             static_cast<uint64_t>(k.glyphIndex);
                h ^= static_cast<uint64_t>(k.faceVersion) * 0x9E3779B97F4A7C15ull;
                return std::hash<uint64_t>{}(h);
            }
        };

        struct LogicalGlyphMetric
        {
            float advance = 0.0f;
            uint64_t lastUsedTick = 0;
        };

        struct GlyphCacheKey
        {
            uint16_t fontId = 0;
            uint32_t faceVersion = 0;
            uint32_t glyphIndex = 0;
            uint16_t fontSize = 0;
            uint16_t rasterScaleQ100 = 100;
            uint8_t styleFlags = 0;

            bool operator==(const GlyphCacheKey& other) const noexcept = default;
        };

        struct GlyphCacheKeyHash
        {
            size_t operator()(const GlyphCacheKey& k) const noexcept
            {
                uint64_t h1 = (static_cast<uint64_t>(k.fontId) << 48) ^
                              (static_cast<uint64_t>(k.fontSize) << 32) ^
                              static_cast<uint64_t>(k.glyphIndex);
                uint64_t h2 = (static_cast<uint64_t>(k.faceVersion) << 32) ^
                              (static_cast<uint64_t>(k.rasterScaleQ100) << 8) ^
                              static_cast<uint64_t>(k.styleFlags);
                return std::hash<uint64_t>{}(h1 ^ (h2 * 0x9E3779B97F4A7C15ull));
            }
        };

        struct AtlasGlyphEntry
        {
            GlyphCacheKey key{};
            uint32_t pageIndex = UINT32_MAX;
            TextureHandle texture{};
            float u0 = 0.0f;
            float v0 = 0.0f;
            float u1 = 0.0f;
            float v1 = 0.0f;
            float widthLogical = 0.0f;
            float heightLogical = 0.0f;
            float bearingXLogical = 0.0f;
            float bearingYLogical = 0.0f;
            uint64_t lastUsedTick = 0;
            uint64_t lastUsedGeneration = 0;
            bool hasBitmap = false;
        };

        struct AtlasPage
        {
            uint32_t id = 0;
            TextureHandle handle{};
            uint32_t width = 0;
            uint32_t height = 0;
            uint32_t cursorX = 0;
            uint32_t cursorY = 0;
            uint32_t rowHeight = 0;
            uint64_t lastUsedGeneration = 0;
            bool retired = false;
        };

        struct ResolvedGlyph
        {
            uint16_t fontId = 0;
            uint32_t faceVersion = 0;
            FT_Face ftFace = nullptr;
            uint32_t glyphIndex = 0;
        };
    }

    struct UIFontSystem::Impl
    {
        static constexpr size_t kMaxLogicalMetrics = 4096;
        static constexpr size_t kMaxEmptyGlyphEntries = 2048;

        FT_Library ftLibrary = nullptr;
        uint32_t atlasPageWidth = 512;
        uint32_t atlasPageHeight = 512;
        uint64_t maxAtlasBytes = 16ull * 1024 * 1024;
        float rasterScale = 1.0f;
        uint16_t rasterScaleQ100 = 100;
        uint64_t currentGeneration = 0;
        uint64_t fontStateRevision = 1;
        uint64_t metricAccessTick = 0;
        uint64_t glyphAccessTick = 0;
        size_t emptyGlyphCount = 0;
        bool defaultPrewarmed = false;

        std::vector<FontFaceRecord> faces;
        std::unordered_map<LogicalMetricKey, LogicalGlyphMetric, LogicalMetricKeyHash> logicalMetrics;
        std::unordered_map<GlyphCacheKey, AtlasGlyphEntry, GlyphCacheKeyHash> atlasGlyphs;
        std::vector<AtlasPage> atlasPages;
        std::vector<uint64_t> scratchEvictTicks;
        std::vector<uint8_t> scratchRgba;

        UIFontSystemStats stats{};

        Impl(uint32_t pageW, uint32_t pageH, uint64_t maxBytes)
            : atlasPageWidth(std::max(64u, pageW))
            , atlasPageHeight(std::max(64u, pageH))
            , maxAtlasBytes(std::max<uint64_t>(uint64_t(std::max(64u, pageW)) * std::max(64u, pageH) * 4ull, maxBytes))
        {
            if (FT_Init_FreeType(&ftLibrary) != 0)
            {
                ZERO_CORE_ERROR("UIFontSystem: FT_Init_FreeType failed");
                ftLibrary = nullptr;
                return;
            }

            // FontId 0 is always the built-in default font
            (void)LoadFontInternal(Detail::kDefaultFontTtf, sizeof(Detail::kDefaultFontTtf), "Inter-Default");
        }

        ~Impl()
        {
            auto& ri = RenderInterface::Get();
            for (AtlasPage& page : atlasPages)
            {
                if (!page.retired && page.handle.IsValid())
                {
                    ri.DestroyTexture(page.handle);
                    page.handle = {};
                    page.retired = true;
                }
            }
            atlasPages.clear();
            atlasGlyphs.clear();
            logicalMetrics.clear();
            scratchEvictTicks.clear();
            scratchRgba.clear();
            emptyGlyphCount = 0;

            for (FontFaceRecord& f : faces)
            {
                if (f.ftFace)
                {
                    FT_Done_Face(f.ftFace);
                    f.ftFace = nullptr;
                }
            }
            faces.clear();

            if (ftLibrary)
            {
                FT_Done_FreeType(ftLibrary);
                ftLibrary = nullptr;
            }
        }

        UIFontId LoadFontInternal(const void* data, size_t sizeBytes, std::string_view debugName)
        {
            if (!ftLibrary || !data || sizeBytes == 0)
                return {};

            FontFaceRecord rec{};
            rec.fontId = static_cast<uint16_t>(faces.size());
            rec.faceVersion = 1;
            rec.debugName = std::string(debugName);
            rec.ownedBytes.resize(sizeBytes);
            std::memcpy(rec.ownedBytes.data(), data, sizeBytes);

            if (FT_New_Memory_Face(ftLibrary,
                                   rec.ownedBytes.data(),
                                   static_cast<FT_Long>(rec.ownedBytes.size()),
                                   0,
                                   &rec.ftFace) != 0)
            {
                ZERO_CORE_ERROR("UIFontSystem: FT_New_Memory_Face failed for '{}'", debugName);
                return {};
            }

            FT_Select_Charmap(rec.ftFace, FT_ENCODING_UNICODE);
            faces.push_back(std::move(rec));
            ++fontStateRevision;
            return UIFontId{ faces.back().fontId };
        }

        [[nodiscard]] const FontFaceRecord* GetPrimaryFace(UIFontId id) const noexcept
        {
            if (faces.empty())
                return nullptr;
            if (id.value < faces.size() && faces[id.value].ftFace)
                return &faces[id.value];
            return faces[0].ftFace ? &faces[0] : nullptr;
        }

        [[nodiscard]] ResolvedGlyph ResolveCodepoint(UIFontId fontId, uint32_t codepoint) const noexcept
        {
            const FontFaceRecord* primary = GetPrimaryFace(fontId);
            if (!primary)
                return {};

            auto tryFace = [&](const FontFaceRecord& f, uint32_t cp) -> ResolvedGlyph {
                if (!f.ftFace)
                    return {};
                const uint32_t gi = FT_Get_Char_Index(f.ftFace, cp);
                if (gi != 0)
                    return { f.fontId, f.faceVersion, f.ftFace, gi };
                return {};
            };

            if (auto r = tryFace(*primary, codepoint); r.glyphIndex != 0)
                return r;

            for (uint16_t fbId : primary->fallbackChain)
            {
                if (fbId < faces.size())
                {
                    if (auto r = tryFace(faces[fbId], codepoint); r.glyphIndex != 0)
                        return r;
                }
            }

            if (primary->fontId != 0)
            {
                if (auto r = tryFace(faces[0], codepoint); r.glyphIndex != 0)
                    return r;
            }

            // Fallback to replacement glyph U+FFFD, then '?', then .notdef (index 0)
            if (codepoint != 0xFFFDu)
            {
                if (auto r = tryFace(*primary, 0xFFFDu); r.glyphIndex != 0)
                    return r;
                if (auto r = tryFace(faces[0], 0xFFFDu); r.glyphIndex != 0)
                    return r;
            }
            if (auto r = tryFace(*primary, '?'); r.glyphIndex != 0)
                return r;

            return { primary->fontId, primary->faceVersion, primary->ftFace, 0 };
        }

        void ComputeFaceLineMetrics(const FontFaceRecord& f, uint16_t fontSize, float& outAscent, float& outDescent, float& outLineHeight)
        {
            const uint32_t logicalPx = std::max<uint32_t>(1u, fontSize);
            FT_Set_Pixel_Sizes(f.ftFace, 0, logicalPx);
            const auto& metrics = f.ftFace->size->metrics;
            outAscent = static_cast<float>(metrics.ascender) / 64.0f;
            outDescent = -static_cast<float>(metrics.descender) / 64.0f;
            outLineHeight = static_cast<float>(metrics.height) / 64.0f;
            if (outLineHeight <= 0.0f)
                outLineHeight = static_cast<float>(logicalPx);
        }

        void EvictStaleLogicalMetrics()
        {
            if (logicalMetrics.empty())
                return;

            scratchEvictTicks.clear();
            scratchEvictTicks.reserve(logicalMetrics.size());
            for (const auto& [k, v] : logicalMetrics)
                scratchEvictTicks.push_back(v.lastUsedTick);

            const size_t mid = scratchEvictTicks.size() / 2;
            std::nth_element(scratchEvictTicks.begin(),
                             scratchEvictTicks.begin() + static_cast<ptrdiff_t>(mid),
                             scratchEvictTicks.end());
            const uint64_t cutoffTick = scratchEvictTicks[mid];

            for (auto it = logicalMetrics.begin(); it != logicalMetrics.end(); )
            {
                if (it->second.lastUsedTick <= cutoffTick)
                    it = logicalMetrics.erase(it);
                else
                    ++it;
            }
        }

        void EvictOldestEmptyGlyphs()
        {
            if (emptyGlyphCount == 0)
                return;

            scratchEvictTicks.clear();
            scratchEvictTicks.reserve(emptyGlyphCount);
            for (const auto& [k, v] : atlasGlyphs)
            {
                if (!v.hasBitmap)
                    scratchEvictTicks.push_back(v.lastUsedTick);
            }
            if (scratchEvictTicks.empty())
            {
                emptyGlyphCount = 0;
                return;
            }

            const size_t mid = scratchEvictTicks.size() / 2;
            std::nth_element(scratchEvictTicks.begin(),
                             scratchEvictTicks.begin() + static_cast<ptrdiff_t>(mid),
                             scratchEvictTicks.end());
            const uint64_t cutoffTick = scratchEvictTicks[mid];

            for (auto it = atlasGlyphs.begin(); it != atlasGlyphs.end(); )
            {
                if (!it->second.hasBitmap && it->second.lastUsedTick <= cutoffTick)
                {
                    it = atlasGlyphs.erase(it);
                    if (emptyGlyphCount > 0)
                        --emptyGlyphCount;
                }
                else
                {
                    ++it;
                }
            }
        }

        float GetLogicalAdvance(const ResolvedGlyph& g, uint16_t fontSize)
        {
            const LogicalMetricKey key{ g.fontId, g.faceVersion, g.glyphIndex, fontSize };
            if (auto it = logicalMetrics.find(key); it != logicalMetrics.end())
            {
                it->second.lastUsedTick = ++metricAccessTick;
                return it->second.advance;
            }

            FT_Set_Pixel_Sizes(g.ftFace, 0, std::max<uint32_t>(1u, fontSize));
            float adv = 0.0f;
            if (FT_Load_Glyph(g.ftFace, g.glyphIndex, FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING) == 0)
            {
                adv = static_cast<float>(g.ftFace->glyph->linearHoriAdvance) / 65536.0f;
            }
            if (logicalMetrics.size() >= kMaxLogicalMetrics)
                EvictStaleLogicalMetrics();
            logicalMetrics.emplace(key, LogicalGlyphMetric{ adv, ++metricAccessTick });
            return adv;
        }

        float GetLogicalKerning(const ResolvedGlyph& prev, const ResolvedGlyph& curr, uint16_t fontSize)
        {
            if (prev.ftFace == nullptr || prev.ftFace != curr.ftFace || !FT_HAS_KERNING(curr.ftFace))
                return 0.0f;

            FT_Set_Pixel_Sizes(curr.ftFace, 0, std::max<uint32_t>(1u, fontSize));
            FT_Vector delta{};
            if (FT_Get_Kerning(curr.ftFace, prev.glyphIndex, curr.glyphIndex, FT_KERNING_UNSCALED, &delta) == 0 && delta.x != 0)
            {
                const float unitsPerEm = static_cast<float>(curr.ftFace->units_per_EM > 0 ? curr.ftFace->units_per_EM : 1000);
                return (static_cast<float>(delta.x) / unitsPerEm) * static_cast<float>(fontSize);
            }
            return 0.0f;
        }

        bool EvictUnusedAtlasPage()
        {
            uint32_t oldestIdx = UINT32_MAX;
            uint64_t oldestGen = UINT64_MAX;
            for (uint32_t i = 0; i < atlasPages.size(); ++i)
            {
                const AtlasPage& p = atlasPages[i];
                if (p.retired)
                    continue;
                // Only evict pages whose last reference is strictly older than MAX_FRAMES_IN_FLIGHT
                if (currentGeneration > MAX_FRAMES_IN_FLIGHT &&
                    p.lastUsedGeneration < currentGeneration - MAX_FRAMES_IN_FLIGHT &&
                    p.lastUsedGeneration < oldestGen)
                {
                    oldestGen = p.lastUsedGeneration;
                    oldestIdx = i;
                }
            }

            if (oldestIdx == UINT32_MAX)
                return false;

            AtlasPage& victim = atlasPages[oldestIdx];
            const bool pruneOldEmpty = currentGeneration > MAX_FRAMES_IN_FLIGHT;
            const uint64_t staleGenCutoff = pruneOldEmpty ? (currentGeneration - MAX_FRAMES_IN_FLIGHT) : 0;
            for (auto it = atlasGlyphs.begin(); it != atlasGlyphs.end(); )
            {
                if (it->second.hasBitmap && it->second.pageIndex == oldestIdx)
                {
                    it = atlasGlyphs.erase(it);
                }
                else if (!it->second.hasBitmap && pruneOldEmpty && it->second.lastUsedGeneration < staleGenCutoff)
                {
                    it = atlasGlyphs.erase(it);
                    if (emptyGlyphCount > 0)
                        --emptyGlyphCount;
                }
                else
                {
                    ++it;
                }
            }

            if (victim.handle.IsValid())
            {
                RenderInterface::Get().DestroyTexture(victim.handle);
                victim.handle = {};
            }
            victim.retired = true;
            ++stats.atlasEvictions;
            return true;
        }

        uint32_t CreateOrReuseAtlasPage()
        {
            const uint64_t pageBytes = static_cast<uint64_t>(atlasPageWidth) * atlasPageHeight * 4ull;
            auto countLiveBytes = [&]() -> uint64_t {
                uint64_t total = 0;
                for (const auto& p : atlasPages)
                {
                    if (!p.retired)
                        total += static_cast<uint64_t>(p.width) * p.height * 4ull;
                }
                return total;
            };

            while (countLiveBytes() + pageBytes > maxAtlasBytes)
            {
                if (!EvictUnusedAtlasPage())
                {
                    ++stats.atlasExhaustions;
                    ZERO_CORE_WARN("UIFontSystem: atlas memory budget ({} bytes) exhausted while all pages in flight", maxAtlasBytes);
                    return UINT32_MAX;
                }
            }

            ImageDesc desc = ImageDesc::Texture2D(atlasPageWidth, atlasPageHeight, PixelFormat::RGBA8_UNorm);
            desc.debugName = "ZeroUI_FontAtlas";
            TextureHandle tex = RenderInterface::Get().CreateTexture(desc);
            if (!tex.IsValid())
            {
                ++stats.atlasExhaustions;
                return UINT32_MAX;
            }

            // Clear page deterministically to white RGB + zero alpha so linear-sampled gutters are clean
            scratchRgba.resize(static_cast<size_t>(pageBytes));
            for (size_t i = 0; i < scratchRgba.size(); i += 4)
            {
                scratchRgba[i + 0] = 255;
                scratchRgba[i + 1] = 255;
                scratchRgba[i + 2] = 255;
                scratchRgba[i + 3] = 0;
            }
            TextureUpdate clearUpd{};
            clearUpd.data = scratchRgba.data();
            clearUpd.dataSize = scratchRgba.size();
            clearUpd.width = atlasPageWidth;
            clearUpd.height = atlasPageHeight;
            RenderInterface::Get().UpdateTexture(tex, clearUpd);

            // Reuse retired slot if one exists
            for (uint32_t i = 0; i < atlasPages.size(); ++i)
            {
                if (atlasPages[i].retired)
                {
                    atlasPages[i] = AtlasPage{ i, tex, atlasPageWidth, atlasPageHeight, 0, 0, 0, currentGeneration, false };
                    return i;
                }
            }

            const uint32_t idx = static_cast<uint32_t>(atlasPages.size());
            atlasPages.push_back(AtlasPage{ idx, tex, atlasPageWidth, atlasPageHeight, 0, 0, 0, currentGeneration, false });
            return idx;
        }

        bool AllocateAtlasRect(uint32_t bmpW, uint32_t bmpH, uint32_t& outPageIdx, uint32_t& outX, uint32_t& outY)
        {
            constexpr uint32_t kGutter = 1;
            const uint32_t allocW = bmpW + kGutter * 2;
            const uint32_t allocH = bmpH + kGutter * 2;

            if (allocW > atlasPageWidth || allocH > atlasPageHeight)
            {
                ++stats.atlasExhaustions;
                return false;
            }

            auto tryPackInPage = [&](AtlasPage& p) -> bool {
                if (p.retired)
                    return false;
                if (p.cursorX + allocW > p.width)
                {
                    p.cursorX = 0;
                    p.cursorY += p.rowHeight;
                    p.rowHeight = 0;
                }
                if (p.cursorY + allocH > p.height)
                    return false;

                outX = p.cursorX + kGutter;
                outY = p.cursorY + kGutter;
                p.cursorX += allocW;
                p.rowHeight = std::max(p.rowHeight, allocH);
                p.lastUsedGeneration = currentGeneration;
                return true;
            };

            for (uint32_t i = 0; i < atlasPages.size(); ++i)
            {
                if (tryPackInPage(atlasPages[i]))
                {
                    outPageIdx = i;
                    return true;
                }
            }

            const uint32_t newIdx = CreateOrReuseAtlasPage();
            if (newIdx == UINT32_MAX)
                return false;

            if (tryPackInPage(atlasPages[newIdx]))
            {
                outPageIdx = newIdx;
                return true;
            }

            return false;
        }

        const AtlasGlyphEntry* GetOrRasterizeGlyph(const ResolvedGlyph& g, uint16_t fontSize)
        {
            const GlyphCacheKey key{
                g.fontId,
                g.faceVersion,
                g.glyphIndex,
                fontSize,
                rasterScaleQ100,
                0
            };

            if (auto it = atlasGlyphs.find(key); it != atlasGlyphs.end())
            {
                it->second.lastUsedTick = ++glyphAccessTick;
                it->second.lastUsedGeneration = currentGeneration;
                if (it->second.hasBitmap && it->second.pageIndex < atlasPages.size())
                    atlasPages[it->second.pageIndex].lastUsedGeneration = currentGeneration;
                ++stats.glyphCacheHits;
                return &it->second;
            }

            ++stats.glyphCacheMisses;

            const uint32_t rasterPx = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(static_cast<float>(fontSize) * rasterScale)));
            FT_Set_Pixel_Sizes(g.ftFace, 0, rasterPx);

            if (FT_Load_Glyph(g.ftFace, g.glyphIndex, FT_LOAD_RENDER) != 0)
                return nullptr;

            const FT_GlyphSlot slot = g.ftFace->glyph;
            const FT_Bitmap& bmp = slot->bitmap;

            AtlasGlyphEntry entry{};
            entry.key = key;
            entry.bearingXLogical = static_cast<float>(slot->bitmap_left) / rasterScale;
            entry.bearingYLogical = static_cast<float>(slot->bitmap_top) / rasterScale;
            entry.widthLogical = static_cast<float>(bmp.width) / rasterScale;
            entry.heightLogical = static_cast<float>(bmp.rows) / rasterScale;

            if (bmp.width > 0 && bmp.rows > 0 && bmp.buffer != nullptr)
            {
                uint32_t pageIdx = 0, dstX = 0, dstY = 0;
                if (!AllocateAtlasRect(bmp.width, bmp.rows, pageIdx, dstX, dstY))
                    return nullptr;

                AtlasPage& page = atlasPages[pageIdx];

                const size_t rgbaSize = static_cast<size_t>(bmp.width) * bmp.rows * 4;
                scratchRgba.assign(rgbaSize, 255);
                const int absPitch = std::abs(bmp.pitch);
                for (uint32_t row = 0; row < bmp.rows; ++row)
                {
                    const uint8_t* srcRow = bmp.pitch >= 0
                        ? (bmp.buffer + row * absPitch)
                        : (bmp.buffer + (bmp.rows - 1 - row) * absPitch);
                    for (uint32_t col = 0; col < bmp.width; ++col)
                    {
                        uint8_t cov = 0;
                        if (bmp.pixel_mode == FT_PIXEL_MODE_GRAY)
                        {
                            cov = srcRow[col];
                        }
                        else if (bmp.pixel_mode == FT_PIXEL_MODE_MONO)
                        {
                            cov = ((srcRow[col >> 3] >> (7 - (col & 7))) & 1u) ? 255 : 0;
                        }
                        scratchRgba[(static_cast<size_t>(row) * bmp.width + col) * 4 + 3] = cov;
                    }
                }

                TextureUpdate upd{};
                upd.data = scratchRgba.data();
                upd.dataSize = rgbaSize;
                upd.dstX = dstX;
                upd.dstY = dstY;
                upd.width = bmp.width;
                upd.height = bmp.rows;
                RenderInterface::Get().UpdateTexture(page.handle, upd);

                entry.hasBitmap = true;
                entry.pageIndex = pageIdx;
                entry.texture = page.handle;
                entry.u0 = static_cast<float>(dstX) / static_cast<float>(page.width);
                entry.v0 = static_cast<float>(dstY) / static_cast<float>(page.height);
                entry.u1 = static_cast<float>(dstX + bmp.width) / static_cast<float>(page.width);
                entry.v1 = static_cast<float>(dstY + bmp.rows) / static_cast<float>(page.height);
            }
            else
            {
                entry.hasBitmap = false;
                entry.pageIndex = UINT32_MAX;
                if (emptyGlyphCount >= kMaxEmptyGlyphEntries)
                    EvictOldestEmptyGlyphs();
                ++emptyGlyphCount;
            }

            entry.lastUsedTick = ++glyphAccessTick;
            entry.lastUsedGeneration = currentGeneration;
            auto [insertedIt, _] = atlasGlyphs.emplace(key, entry);
            return &insertedIt->second;
        }
    };

    UIFontSystem::UIFontSystem(uint32_t atlasPageWidth, uint32_t atlasPageHeight, uint64_t maxAtlasBytes)
        : m_impl(std::make_unique<Impl>(atlasPageWidth, atlasPageHeight, maxAtlasBytes))
    {
    }

    UIFontSystem::~UIFontSystem() = default;

    void UIFontSystem::PrewarmDefaultFont(uint16_t defaultSize)
    {
        if (!m_impl || m_impl->defaultPrewarmed)
            return;
        m_impl->defaultPrewarmed = true;

        UIGlyphRun scratch;
        UITextStyle style{};
        style.fontSize = defaultSize;

        // Prewarm printable ASCII + replacement glyph
        std::string ascii;
        ascii.reserve(96);
        for (char c = 0x20; c <= 0x7E; ++c)
            ascii.push_back(c);
        BuildGlyphRun(ascii, style, true, scratch);

        const char replacementUtf8[] = "\xEF\xBF\xBD"; // U+FFFD
        BuildGlyphRun(std::string_view(replacementUtf8, 3), style, true, scratch);
    }

    UIFontId UIFontSystem::LoadFontFromMemory(const void* data, size_t sizeBytes, std::string_view debugName)
    {
        return m_impl ? m_impl->LoadFontInternal(data, sizeBytes, debugName) : UIFontId{};
    }

    UIFontId UIFontSystem::LoadFontFromFile(std::string_view path)
    {
        std::ifstream file(std::string(path), std::ios::binary | std::ios::ate);
        if (!file.is_open())
        {
            ZERO_CORE_ERROR("UIFontSystem: failed to open font '{}'", path);
            return {};
        }

        const std::streamsize size = file.tellg();
        if (size <= 0)
            return {};

        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        file.seekg(0, std::ios::beg);
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        return LoadFontFromMemory(bytes.data(), bytes.size(), path);
    }

    bool UIFontSystem::AddFallbackFont(UIFontId primary, UIFontId fallback)
    {
        if (!m_impl || primary.value >= m_impl->faces.size() || fallback.value >= m_impl->faces.size())
            return false;
        if (primary == fallback)
            return false;

        auto& chain = m_impl->faces[primary.value].fallbackChain;
        if (std::find(chain.begin(), chain.end(), fallback.value) == chain.end())
        {
            chain.push_back(fallback.value);
            ++m_impl->faces[primary.value].faceVersion;
            ++m_impl->fontStateRevision;
        }
        return true;
    }

    void UIFontSystem::SetRasterScale(float rasterScale)
    {
        if (!m_impl)
            return;
        const float clamped = std::clamp(rasterScale, 0.25f, 8.0f);
        const uint16_t q100 = static_cast<uint16_t>(std::lround(clamped * 100.0f));
        if (q100 != m_impl->rasterScaleQ100)
        {
            m_impl->rasterScale = static_cast<float>(q100) / 100.0f;
            m_impl->rasterScaleQ100 = q100;
            ++m_impl->fontStateRevision;
        }
    }

    float UIFontSystem::GetRasterScale() const noexcept
    {
        return m_impl ? m_impl->rasterScale : 1.0f;
    }

    void UIFontSystem::BeginFrame(uint64_t layoutGeneration)
    {
        if (m_impl)
            m_impl->currentGeneration = layoutGeneration;
    }

    void UIFontSystem::BuildGlyphRun(std::string_view utf8Text,
                                     const UITextStyle& style,
                                     bool emitQuads,
                                     UIGlyphRun& outRun)
    {
        outRun.quads.clear();
        outRun.totalWidth = 0.0f;
        outRun.ascent = 0.0f;
        outRun.descent = 0.0f;
        outRun.lineHeight = 0.0f;

        if (!m_impl || m_impl->faces.empty())
            return;

        const uint16_t fontSize = style.fontSize > 0 ? style.fontSize : 16;
        const FontFaceRecord* primary = m_impl->GetPrimaryFace(style.fontId);
        if (!primary || !primary->ftFace)
            return;

        m_impl->ComputeFaceLineMetrics(*primary, fontSize, outRun.ascent, outRun.descent, outRun.lineHeight);

        if (utf8Text.empty())
            return;

        float cursorX = 0.0f;
        ResolvedGlyph prevGlyph{};
        bool hasPrev = false;
        size_t cursor = 0;
        const float extraSpacing = static_cast<float>(style.letterSpacing);

        while (cursor < utf8Text.size())
        {
            const uint32_t cp = DecodeUtf8Next(utf8Text.data(), utf8Text.size(), cursor);
            if (cp == '\r' || cp == '\n')
                continue;

            const ResolvedGlyph g = m_impl->ResolveCodepoint(style.fontId, cp);
            if (hasPrev)
            {
                cursorX += extraSpacing;
                cursorX += m_impl->GetLogicalKerning(prevGlyph, g, fontSize);
            }

            if (emitQuads)
            {
                const AtlasGlyphEntry* atlasEntry = m_impl->GetOrRasterizeGlyph(g, fontSize);
                if (atlasEntry && atlasEntry->hasBitmap && atlasEntry->texture.IsValid())
                {
                    outRun.quads.push_back(UIGlyphQuad{
                        cursorX + atlasEntry->bearingXLogical,
                        outRun.ascent - atlasEntry->bearingYLogical,
                        atlasEntry->widthLogical,
                        atlasEntry->heightLogical,
                        atlasEntry->u0,
                        atlasEntry->v0,
                        atlasEntry->u1,
                        atlasEntry->v1,
                        atlasEntry->texture
                    });
                }
            }

            cursorX += m_impl->GetLogicalAdvance(g, fontSize);
            prevGlyph = g;
            hasPrev = true;
        }

        outRun.totalWidth = cursorX;
    }

    UIFontSystemStats UIFontSystem::GetStats() const noexcept
    {
        if (!m_impl)
            return {};
        UIFontSystemStats s = m_impl->stats;
        uint32_t livePages = 0;
        uint64_t liveBytes = 0;
        for (const auto& p : m_impl->atlasPages)
        {
            if (!p.retired)
            {
                ++livePages;
                liveBytes += static_cast<uint64_t>(p.width) * p.height * 4ull;
            }
        }
        s.atlasPageCount = livePages;
        s.atlasMemoryBytes = liveBytes;
        s.logicalMetricCacheCount = m_impl->logicalMetrics.size();
        s.atlasGlyphCacheCount = m_impl->atlasGlyphs.size();
        return s;
    }

    uint64_t UIFontSystem::GetFontStateRevision() const noexcept
    {
        return m_impl ? m_impl->fontStateRevision : 0;
    }
}
