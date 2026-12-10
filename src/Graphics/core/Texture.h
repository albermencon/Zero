#pragma once
#include <Engine/Graphics/ImageDesc.h>
#include <cstdint>

namespace Zero
{
    class Texture
    {
    public:
        Texture(const ImageDesc& desc, uint64_t version) noexcept
            : m_width(desc.width)
            , m_height(desc.height)
            , m_mipLevels(desc.mipLevels)
            , m_arrayLayers(desc.arrayLayers)
            , m_format(desc.format)
            , m_usage(desc.usage)
            , m_version(version)
        {
        }

        virtual ~Texture() = default;

        [[nodiscard]] uint32_t GetWidth() const noexcept { return m_width; }
        [[nodiscard]] uint32_t GetHeight() const noexcept { return m_height; }
        [[nodiscard]] uint32_t GetMipLevels() const noexcept { return m_mipLevels; }
        [[nodiscard]] uint32_t GetArrayLayers() const noexcept { return m_arrayLayers; }
        [[nodiscard]] PixelFormat GetFormat() const noexcept { return m_format; }
        [[nodiscard]] ImageUsage GetUsage() const noexcept { return m_usage; }
        [[nodiscard]] uint64_t GetVersion() const noexcept { return m_version; }

    protected:
        uint32_t m_width = 0;
        uint32_t m_height = 0;
        uint32_t m_mipLevels = 1;
        uint32_t m_arrayLayers = 1;
        PixelFormat m_format = PixelFormat::RGBA8_UNorm;
        ImageUsage m_usage = ImageUsage::Sampled;
        uint64_t m_version = 0;
    };
}
