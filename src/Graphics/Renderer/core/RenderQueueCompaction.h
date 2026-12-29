#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace Zero
{
    template <typename T, typename Pred>
    inline size_t CompactUnorderedIf(std::vector<T>& items, Pred&& shouldRemove)
    {
        size_t i = 0;
        size_t count = items.size();
        size_t removed = 0;

        while (i < count)
        {
            if (shouldRemove(items[i]))
            {
                --count;
                if (i < count)
                    items[i] = std::move(items[count]);
                ++removed;
                continue;
            }
            ++i;
        }

        items.resize(count);
        return removed;
    }

    template <typename T, typename Pred>
    inline size_t CompactOrderedIf(std::vector<T>& items, Pred&& shouldRemove)
    {
        const size_t n = items.size();
        size_t write = 0;

        for (size_t read = 0; read < n; ++read)
        {
            if (!shouldRemove(items[read]))
            {
                if (write != read)
                    items[write] = std::move(items[read]);
                ++write;
            }
        }

        const size_t removed = n - write;
        items.resize(write);
        return removed;
    }

    class FlatKeySet
    {
    public:
        void Reset(size_t expectedCount)
        {
            size_t required = 64;
            const size_t target = expectedCount * 2;
            while (required < target)
                required <<= 1;

            if (m_entries.size() < required)
            {
                m_entries.assign(required, Entry{});
                m_mask = required - 1;
                m_stamp = 1;
                return;
            }

            ++m_stamp;
            if (m_stamp == 0)
            {
                for (auto& e : m_entries)
                    e.stamp = 0;
                m_stamp = 1;
            }
        }

        void Insert(uint32_t key) noexcept
        {
            size_t slot = HashKey(key) & m_mask;
            while (m_entries[slot].stamp == m_stamp)
            {
                if (m_entries[slot].key == key)
                    return;
                slot = (slot + 1) & m_mask;
            }
            m_entries[slot].key = key;
            m_entries[slot].stamp = m_stamp;
        }

        [[nodiscard]] bool Contains(uint32_t key) const noexcept
        {
            if (m_entries.empty())
                return false;

            size_t slot = HashKey(key) & m_mask;
            while (m_entries[slot].stamp == m_stamp)
            {
                if (m_entries[slot].key == key)
                    return true;
                slot = (slot + 1) & m_mask;
            }
            return false;
        }

    private:
        struct Entry
        {
            uint32_t key = 0;
            uint32_t stamp = 0;
        };

        static uint32_t HashKey(uint32_t x) noexcept
        {
            x ^= x >> 16;
            x *= 0x7feb352du;
            x ^= x >> 15;
            x *= 0x846ca68bu;
            x ^= x >> 16;
            return x;
        }

        std::vector<Entry> m_entries;
        size_t m_mask = 0;
        uint32_t m_stamp = 0;
    };

    template <typename T, typename KeyExtractor>
    inline size_t FilterByRemovedKeys(
        std::vector<T>& items,
        std::span<const uint32_t> removedKeys,
        FlatKeySet& scratchSet,
        KeyExtractor&& getKey)
    {
        if (items.empty() || removedKeys.empty())
            return 0;

        scratchSet.Reset(removedKeys.size());
        for (uint32_t key : removedKeys)
            scratchSet.Insert(key);

        return CompactOrderedIf(items, [&scratchSet, &getKey](const T& item) {
            return scratchSet.Contains(getKey(item));
        });
    }
}
