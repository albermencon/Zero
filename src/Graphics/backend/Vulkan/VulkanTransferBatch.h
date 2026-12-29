#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace Zero
{
    struct PendingBufferCopy
    {
        VkBuffer srcBuffer = VK_NULL_HANDLE;
        VkBuffer dstBuffer = VK_NULL_HANDLE;
        VkDeviceSize srcOffset = 0;
        VkDeviceSize dstOffset = 0;
        VkDeviceSize size = 0;
    };

    struct BufferByteRange
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        VkDeviceSize size = 0;
    };

    struct BufferBounds
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize minOff = 0;
        VkDeviceSize maxEnd = 0;
    };

    struct TransferBatchScratch
    {
        std::vector<BufferByteRange> writtenRanges;
        std::vector<BufferByteRange> readRanges;
        std::vector<BufferBounds> writtenBounds;
        std::vector<BufferBounds> readBounds;
        std::vector<PendingBufferCopy> waveCopies;
        std::vector<VkBufferCopy> regions;

        void clear() noexcept
        {
            writtenRanges.clear();
            readRanges.clear();
            writtenBounds.clear();
            readBounds.clear();
            waveCopies.clear();
            regions.clear();
        }
    };

    struct TransferBatchResult
    {
        bool hasUnsyncedBufferTransfers = false;
        size_t copyCommandCount = 0;
        size_t regionCount = 0;
        size_t barrierCount = 0;
    };

    inline bool ByteRangesOverlap(VkDeviceSize aOff, VkDeviceSize aSize, VkDeviceSize bOff, VkDeviceSize bSize) noexcept
    {
        if (aSize == 0 || bSize == 0)
            return false;
        return aOff < bOff ? (bOff - aOff) < aSize : (aOff - bOff) < bSize;
    }

    inline bool BoundsMightOverlap(std::span<const BufferBounds> bounds, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size) noexcept
    {
        for (const auto& b : bounds)
        {
            if (b.buffer == buffer)
                return !(offset >= b.maxEnd || (offset < b.minOff && (b.minOff - offset) >= size));
        }
        return false;
    }

    inline void UpdateBounds(std::vector<BufferBounds>& bounds, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size)
    {
        const VkDeviceSize end = offset + size;
        for (auto& b : bounds)
        {
            if (b.buffer == buffer)
            {
                if (offset < b.minOff) b.minOff = offset;
                if (end > b.maxEnd) b.maxEnd = end;
                return;
            }
        }
        bounds.push_back({ buffer, offset, end });
    }

    inline bool IsRangeOverlappingAny(
        std::span<const BufferBounds> bounds,
        std::span<const BufferByteRange> ranges,
        VkBuffer buffer,
        VkDeviceSize offset,
        VkDeviceSize size) noexcept
    {
        if (!BoundsMightOverlap(bounds, buffer, offset, size))
            return false;
        for (const auto& r : ranges)
        {
            if (r.buffer == buffer && ByteRangesOverlap(offset, size, r.offset, r.size))
                return true;
        }
        return false;
    }

    inline void AppendMergedRange(std::vector<BufferByteRange>& ranges, std::vector<BufferBounds>& bounds, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size)
    {
        UpdateBounds(bounds, buffer, offset, size);
        const size_t n = ranges.size();
        const size_t stop = n > 8 ? n - 8 : 0;
        for (size_t i = n; i > stop; --i)
        {
            auto& r = ranges[i - 1];
            if (r.buffer == buffer)
            {
                if (r.offset <= offset && (offset - r.offset) == r.size)
                {
                    r.size += size;
                    return;
                }
                if (offset <= r.offset && (r.offset - offset) == size)
                {
                    r.offset = offset;
                    r.size += size;
                    return;
                }
            }
        }
        ranges.push_back({ buffer, offset, size });
    }

    inline bool PendingCopyLess(const PendingBufferCopy& a, const PendingBufferCopy& b) noexcept
    {
        if (a.srcBuffer != b.srcBuffer) return a.srcBuffer < b.srcBuffer;
        if (a.dstBuffer != b.dstBuffer) return a.dstBuffer < b.dstBuffer;
        if (a.srcOffset != b.srcOffset) return a.srcOffset < b.srcOffset;
        return a.dstOffset < b.dstOffset;
    }

    inline bool CanCoalesceCopy(const VkBufferCopy& prev, const PendingBufferCopy& cur) noexcept
    {
        return prev.srcOffset <= cur.srcOffset && (cur.srcOffset - prev.srcOffset) == prev.size &&
               prev.dstOffset <= cur.dstOffset && (cur.dstOffset - prev.dstOffset) == prev.size;
    }

    template<typename EmitCopyFn, typename EmitBarrierFn>
    TransferBatchResult RecordBatchedBufferCopies(
        std::span<const PendingBufferCopy> pendingCopies,
        VkBuffer stagingBuffer,
        std::span<const VkBuffer> graphSyncedBuffers,
        TransferBatchScratch& scratch,
        EmitCopyFn&& emitCopy,
        EmitBarrierFn&& emitBarrier,
        size_t maxTrackedRanges = 4096)
    {
        TransferBatchResult result{};
        if (pendingCopies.empty())
            return result;

        scratch.clear();
        bool waveNeedsSort = false;

        auto flushWave = [&]()
        {
            if (scratch.waveCopies.empty())
                return;

            if (waveNeedsSort && scratch.waveCopies.size() > 1)
                std::ranges::sort(scratch.waveCopies, PendingCopyLess);

            VkBuffer curSrc = scratch.waveCopies[0].srcBuffer;
            VkBuffer curDst = scratch.waveCopies[0].dstBuffer;
            scratch.regions.clear();

            for (const auto& c : scratch.waveCopies)
            {
                if (c.srcBuffer != curSrc || c.dstBuffer != curDst)
                {
                    emitCopy(curSrc, curDst, std::span<const VkBufferCopy>(scratch.regions));
                    ++result.copyCommandCount;
                    result.regionCount += scratch.regions.size();
                    scratch.regions.clear();
                    curSrc = c.srcBuffer;
                    curDst = c.dstBuffer;
                }

                if (!scratch.regions.empty() && CanCoalesceCopy(scratch.regions.back(), c))
                {
                    scratch.regions.back().size += c.size;
                }
                else
                {
                    scratch.regions.push_back({ c.srcOffset, c.dstOffset, c.size });
                }
            }

            if (!scratch.regions.empty())
            {
                emitCopy(curSrc, curDst, std::span<const VkBufferCopy>(scratch.regions));
                ++result.copyCommandCount;
                result.regionCount += scratch.regions.size();
                scratch.regions.clear();
            }

            scratch.waveCopies.clear();
            scratch.writtenRanges.clear();
            scratch.readRanges.clear();
            scratch.writtenBounds.clear();
            scratch.readBounds.clear();
            waveNeedsSort = false;
        };

        for (const auto& copy : pendingCopies)
        {
            if (copy.size == 0)
                continue;

            const bool isDeviceSrc = copy.srcBuffer != stagingBuffer;
            const bool hasHazard =
                (isDeviceSrc && IsRangeOverlappingAny(scratch.writtenBounds, scratch.writtenRanges, copy.srcBuffer, copy.srcOffset, copy.size)) ||
                IsRangeOverlappingAny(scratch.writtenBounds, scratch.writtenRanges, copy.dstBuffer, copy.dstOffset, copy.size) ||
                IsRangeOverlappingAny(scratch.readBounds, scratch.readRanges, copy.dstBuffer, copy.dstOffset, copy.size);

            if (hasHazard || scratch.writtenRanges.size() >= maxTrackedRanges || scratch.readRanges.size() >= maxTrackedRanges)
            {
                flushWave();
                emitBarrier();
                ++result.barrierCount;
            }

            if (!result.hasUnsyncedBufferTransfers &&
                (graphSyncedBuffers.empty() ||
                 std::ranges::find(graphSyncedBuffers, copy.dstBuffer) == graphSyncedBuffers.end()))
            {
                result.hasUnsyncedBufferTransfers = true;
            }

            if (!waveNeedsSort && !scratch.waveCopies.empty() && PendingCopyLess(copy, scratch.waveCopies.back()))
                waveNeedsSort = true;

            scratch.waveCopies.push_back(copy);
            AppendMergedRange(scratch.writtenRanges, scratch.writtenBounds, copy.dstBuffer, copy.dstOffset, copy.size);
            if (isDeviceSrc)
                AppendMergedRange(scratch.readRanges, scratch.readBounds, copy.srcBuffer, copy.srcOffset, copy.size);
        }

        flushWave();
        return result;
    }
}
