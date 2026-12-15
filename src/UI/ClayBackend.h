#pragma once
#include <Engine/UI/UITypes.h>
#include <Engine/UI/UIBuilder.h>
#include <Engine/UI/UIFrame.h>
#include <Engine/Graphics/ResourceHandle.h>
#include "clay.h"
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Zero
{
    class FrameByteArena
    {
    public:
        static constexpr size_t SlabSize = 16 * 1024;
        static constexpr size_t MaxRetainedSlabs = 4;

        void Reset() noexcept
        {
            if (m_slabs.size() > MaxRetainedSlabs)
            {
                m_slabs.resize(MaxRetainedSlabs);
                m_slabCapacities.resize(MaxRetainedSlabs);
            }
            m_slabIndex = 0;
            m_offset = 0;
        }

        void* Allocate(size_t size, size_t alignment = alignof(std::max_align_t))
        {
            if (size == 0)
                return nullptr;

            if (alignment == 0)
                alignment = 1;
            const size_t alignMask = alignment - 1;
            if (m_slabs.empty())
                AddSlab(std::max(SlabSize, size + alignment));

            auto alignOffsetInSlab = [&](size_t slabIdx, size_t rawOffset) noexcept -> size_t {
                const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(m_slabs[slabIdx].get());
                const uintptr_t alignedAddr = (baseAddr + rawOffset + alignMask) & ~alignMask;
                return static_cast<size_t>(alignedAddr - baseAddr);
            };

            size_t aligned = alignOffsetInSlab(m_slabIndex, m_offset);
            if (aligned + size > m_slabCapacities[m_slabIndex])
            {
                bool reused = false;
                for (size_t next = m_slabIndex + 1; next < m_slabs.size(); ++next)
                {
                    const size_t nextAligned = alignOffsetInSlab(next, 0);
                    if (nextAligned + size <= m_slabCapacities[next])
                    {
                        m_slabIndex = next;
                        m_offset = 0;
                        aligned = nextAligned;
                        reused = true;
                        break;
                    }
                }

                if (!reused)
                {
                    AddSlab(std::max(SlabSize, size + alignment));
                    m_slabIndex = m_slabs.size() - 1;
                    m_offset = 0;
                    aligned = alignOffsetInSlab(m_slabIndex, 0);
                }
            }

            void* ptr = m_slabs[m_slabIndex].get() + aligned;
            m_offset = aligned + size;
            return ptr;
        }

        [[nodiscard]] size_t SlabCount() const noexcept { return m_slabs.size(); }

        Clay_String StoreString(std::string_view sv)
        {
            if (sv.empty())
                return Clay_String{ false, 0, "" };

            char* dst = static_cast<char*>(Allocate(sv.size() + 1, 1));
            std::memcpy(dst, sv.data(), sv.size());
            dst[sv.size()] = '\0';
            return Clay_String{ false, static_cast<int32_t>(sv.size()), dst };
        }

    private:
        void AddSlab(size_t capacity)
        {
            m_slabs.push_back(std::make_unique<uint8_t[]>(capacity));
            m_slabCapacities.push_back(capacity);
        }

        std::vector<std::unique_ptr<uint8_t[]>> m_slabs;
        std::vector<size_t> m_slabCapacities;
        size_t m_slabIndex = 0;
        size_t m_offset = 0;
    };

    struct UICustomPayloadRecord
    {
        UICustomDrawFn fn = nullptr;
        const void* payload = nullptr;
    };

    struct UIImageRecord
    {
        TextureHandle texture{};
        uint32_t width = 0;
        uint32_t height = 0;
    };

    struct UIImageDrawPayload
    {
        TextureHandle texture{};
        UIColor tint = UIColor::White();
        float u0 = 0.0f;
        float v0 = 0.0f;
        float u1 = 1.0f;
        float v1 = 1.0f;
    };

    struct UIBuilderImpl
    {
        FrameByteArena arena;
        std::vector<uint32_t> screenSeeds;
        const std::unordered_map<uint32_t, UIImageRecord>* images = nullptr;

        float layoutWidth = 0.0f;
        float layoutHeight = 0.0f;
        int32_t openContainerDepth = 0;

        // Interaction state snapshot for current build
        UIElementId hoveredId{};
        UIElementId focusedId{};
        UIElementId pressedId{};
        UIElementId activatedId{};
        bool modalDismissed = false;

        struct ContainerScopeState
        {
            int16_t zIndex = 0;
            bool pushedClip = false;
        };

        std::vector<ContainerScopeState> containerScopeStack;
        std::vector<UIElementId> clipOwnerStack;
        std::vector<UIHitRegion> pendingHitRegions;
        std::vector<UIElementId> pendingClipOwners;

        [[nodiscard]] uint32_t CurrentScreenSeed() const noexcept
        {
            return screenSeeds.empty() ? 0x9E3779B9u : screenSeeds.back();
        }
    };

    inline constexpr Clay_Color ToClayColor(UIColor c) noexcept
    {
        return Clay_Color{
            static_cast<float>(c.r),
            static_cast<float>(c.g),
            static_cast<float>(c.b),
            static_cast<float>(c.a)
        };
    }

    inline constexpr UIColor FromClayColor(Clay_Color c) noexcept
    {
        auto clampU8 = [](float v) -> uint8_t {
            if (v <= 0.0f) return 0;
            if (v >= 255.0f) return 255;
            return static_cast<uint8_t>(v + 0.5f);
        };
        return UIColor{ clampU8(c.r), clampU8(c.g), clampU8(c.b), clampU8(c.a) };
    }
}
