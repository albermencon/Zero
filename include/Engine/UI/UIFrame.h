#pragma once
#include <Engine/Core.h>
#include <Engine/Graphics/ResourceHandle.h>
#include <Engine/UI/UITypes.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Zero
{
    struct ZERO_API UIVertex
    {
        float x = 0.0f;
        float y = 0.0f;
        float u = 0.0f;
        float v = 0.0f;
        uint8_t r = 255;
        uint8_t g = 255;
        uint8_t b = 255;
        uint8_t a = 255;
    };

    static_assert(sizeof(UIVertex) == 20, "UIVertex must match Layouts::Pos2_UV2_Col4 (20 bytes)");
    static_assert(offsetof(UIVertex, x) == 0);
    static_assert(offsetof(UIVertex, u) == 8);
    static_assert(offsetof(UIVertex, r) == 16);

    struct ZERO_API UIScissorRect
    {
        int32_t x = 0;
        int32_t y = 0;
        uint32_t width = 0;
        uint32_t height = 0;

        constexpr bool operator==(const UIScissorRect& other) const noexcept = default;
    };

    struct ZERO_API UIBatch
    {
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
        TextureHandle texture{};
        UIScissorRect clipRect{};
    };

    struct ZERO_API UIHitRegion
    {
        UIElementId id{};
        UIRect bounds{};
        UIRect clipBounds{};
        int16_t zIndex = 0;
        bool hasClip = false;
        bool focusable = false;
        bool interactive = false;
        bool scrollContainer = false;
        bool capturesPointer = true;
        bool modal = false;
    };

    struct ZERO_API UIFrame
    {
        float layoutWidth = 0.0f;
        float layoutHeight = 0.0f;
        uint32_t framebufferWidth = 0;
        uint32_t framebufferHeight = 0;
        uint64_t surfaceRevision = 0;
        uint64_t layoutGeneration = 0;

        std::vector<UIVertex> vertices;
        std::vector<uint32_t> indices;
        std::vector<UIBatch> batches;
        std::vector<TextureHandle> referencedTextures;

        void Reset() noexcept
        {
            layoutWidth = 0.0f;
            layoutHeight = 0.0f;
            framebufferWidth = 0;
            framebufferHeight = 0;
            surfaceRevision = 0;
            layoutGeneration = 0;
            vertices.clear();
            indices.clear();
            batches.clear();
            referencedTextures.clear();
        }
    };
}
