#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <vector>

namespace Zero
{
    class FrameRingArena
    {
    public:
        static constexpr uint64_t InvalidOffset = UINT64_MAX;

        struct Allocation
        {
            uint64_t offset = InvalidOffset;
            uint64_t size = 0;
            uint64_t consumedBytes = 0;

            [[nodiscard]] bool IsValid() const noexcept { return offset != InvalidOffset; }
        };

        void Init(uint64_t capacity, uint64_t minAlignment = 16u)
        {
            m_capacity = capacity;
            m_minAlignment = NormalizeAlignment(minAlignment == 0u ? 16u : minAlignment);
            m_head = 0u;
            m_tail = 0u;
            m_used = 0u;
            m_pending.clear();
            m_pendingHead = 0u;
            m_pending.reserve(32u);
        }

        [[nodiscard]] Allocation Allocate(uint64_t size, uint64_t alignment = 0u) noexcept
        {
            if (size == 0u || m_capacity == 0u || size > m_capacity)
                return {};

            const uint64_t align = std::max(m_minAlignment, NormalizeAlignment(alignment == 0u ? m_minAlignment : alignment));
            const uint64_t alignedHead = AlignUp(m_head, align);
            if (alignedHead >= m_head && alignedHead <= m_capacity && size <= m_capacity - alignedHead)
            {
                const uint64_t pad = alignedHead - m_head;
                const uint64_t total = pad + size;
                if (total <= m_capacity - m_used)
                {
                    m_head = alignedHead + size;
                    if (m_head == m_capacity)
                        m_head = 0u;
                    m_used += total;
                    return { alignedHead, size, total };
                }
            }

            const uint64_t wrapPad = m_capacity - m_head;
            if (wrapPad <= m_capacity - m_used && size <= (m_capacity - m_used) - wrapPad)
            {
                m_head = (size == m_capacity) ? 0u : size;
                m_used += wrapPad + size;
                return { 0u, size, wrapPad + size };
            }

            return {};
        }

        void SealFrame(uint64_t consumedBytes, uint64_t epoch)
        {
            if (consumedBytes == 0u)
                return;

            if (m_pendingHead < m_pending.size() && m_pending.back().epoch == epoch)
            {
                m_pending.back().bytes += consumedBytes;
                return;
            }

            if (m_pendingHead > 0u && m_pendingHead * 2u >= m_pending.size())
            {
                m_pending.erase(m_pending.begin(), m_pending.begin() + static_cast<ptrdiff_t>(m_pendingHead));
                m_pendingHead = 0u;
            }

            m_pending.push_back({ consumedBytes, epoch });
        }

        void ReclaimCompleted(uint64_t completedEpoch) noexcept
        {
            while (m_pendingHead < m_pending.size() && m_pending[m_pendingHead].epoch <= completedEpoch)
            {
                const uint64_t bytes = m_pending[m_pendingHead].bytes;
                ++m_pendingHead;
                m_used = (bytes <= m_used) ? (m_used - bytes) : 0u;
                m_tail = (m_capacity > 0u) ? ((m_tail + bytes) % m_capacity) : 0u;
            }

            if (m_pendingHead == m_pending.size())
            {
                m_pending.clear();
                m_pendingHead = 0u;
            }

            if (m_used == 0u)
            {
                m_head = 0u;
                m_tail = 0u;
            }
        }

        void Reset() noexcept
        {
            m_head = 0u;
            m_tail = 0u;
            m_used = 0u;
            m_pending.clear();
            m_pendingHead = 0u;
        }

        [[nodiscard]] uint64_t Capacity() const noexcept { return m_capacity; }
        [[nodiscard]] uint64_t UsedBytes() const noexcept { return m_used; }
        [[nodiscard]] uint64_t HeadOffset() const noexcept { return m_head; }
        [[nodiscard]] uint64_t TailOffset() const noexcept { return m_tail; }
        [[nodiscard]] uint64_t MinAlignment() const noexcept { return m_minAlignment; }

    private:
        struct SealedRange
        {
            uint64_t bytes = 0u;
            uint64_t epoch = 0u;
        };

        [[nodiscard]] static uint64_t NormalizeAlignment(uint64_t alignment) noexcept
        {
            return std::bit_ceil(std::max<uint64_t>(alignment, 1u));
        }

        [[nodiscard]] static uint64_t AlignUp(uint64_t value, uint64_t pow2Align) noexcept
        {
            const uint64_t mask = pow2Align - 1u;
            if (value > UINT64_MAX - mask)
                return UINT64_MAX;
            return (value + mask) & ~mask;
        }

        uint64_t m_capacity = 0u;
        uint64_t m_minAlignment = 16u;
        uint64_t m_head = 0u;
        uint64_t m_tail = 0u;
        uint64_t m_used = 0u;
        std::vector<SealedRange> m_pending;
        size_t m_pendingHead = 0u;
    };
}
