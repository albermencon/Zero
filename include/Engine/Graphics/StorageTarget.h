#pragma once

#include <Engine/Graphics/ImageDesc.h>
#include <Engine/Graphics/RenderInterface.h>
#include <Engine/Graphics/ResourceHandle.h>

#include <cstdint>

namespace Zero
{
    struct StorageTarget2D
    {
        TextureHandle handle{};
        uint32_t width = 0u;
        uint32_t height = 0u;
        PixelFormat format = PixelFormat::Undefined;

        [[nodiscard]] bool Ensure(uint32_t w, uint32_t h, PixelFormat fmt, const char* debugName = nullptr)
        {
            if (w == 0u || h == 0u)
                return false;

            auto& ri = RenderInterface::Get();
            if (!handle.IsValid() || width != w || height != h || format != fmt)
            {
                if (handle.IsValid())
                    ri.DestroyTexture(handle);

                ImageDesc desc = ImageDesc::StorageTarget(w, h, fmt);
                desc.debugName = debugName;
                handle = ri.CreateTexture(desc);
                if (handle.IsValid())
                {
                    width = w;
                    height = h;
                    format = fmt;
                }
                else
                {
                    width = 0u;
                    height = 0u;
                    format = PixelFormat::Undefined;
                }
            }

            return IsReady();
        }

        [[nodiscard]] uint32_t GetBindlessIndex() const noexcept
        {
            if (!handle.IsValid())
                return 0u;
            const auto& ri = RenderInterface::Get();
            return ri.IsReady(handle) ? ri.GetTextureBindlessIndex(handle) : 0u;
        }

        [[nodiscard]] bool IsReady() const noexcept
        {
            if (!handle.IsValid())
                return false;
            const auto& ri = RenderInterface::Get();
            return ri.IsReady(handle) && ri.GetStorageBindlessIndex(handle, 0u) != UINT32_MAX;
        }

        void Reset()
        {
            if (handle.IsValid())
            {
                RenderInterface::Get().DestroyTexture(handle);
                handle = {};
            }
            width = 0u;
            height = 0u;
            format = PixelFormat::Undefined;
        }
    };
}
