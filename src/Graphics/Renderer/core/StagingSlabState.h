#pragma once

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace Zero
{
    enum class FlushWaitResult : uint8_t
    {
        Success = 0,
        Timeout,
        Error
    };

    struct TransferSlotState
    {
        bool initialized = false;
        bool inUse = false;
        bool needsReset = false;
        uint64_t generation = 0;
    };

    struct FlushAcquire
    {
        bool shouldFlush = false;
        bool needsAllocate = false;
        bool needsReset = false;
        uint64_t generation = 0;
    };

    template<size_t SlotCount = 3>
    struct StagingSlabState
    {
        static_assert(SlotCount > 0, "SlotCount must be positive");

        size_t slabCursor = 0;
        size_t slabSize = 0;
        uint32_t flushCount = 0;
        uint64_t allocationCount = 0;
        uint64_t reuseCount = 0;
        uint64_t retiredCount = 0;
        std::array<TransferSlotState, SlotCount> slots{};

        constexpr explicit StagingSlabState(size_t sizeBytes = 0) noexcept
            : slabSize(sizeBytes)
        {
        }

        void resetFrame() noexcept
        {
            slabCursor = 0;
            flushCount = 0;
        }

        void resetCursor() noexcept
        {
            slabCursor = 0;
        }

        [[nodiscard]] bool needsFlush(size_t alignedSize) const noexcept
        {
            return slabCursor + alignedSize > slabSize && slabCursor > 0;
        }

        [[nodiscard]] bool canFit(size_t alignedSize) const noexcept
        {
            return slabCursor + alignedSize <= slabSize;
        }

        void advanceCursor(size_t alignedSize) noexcept
        {
            slabCursor += alignedSize;
        }

        [[nodiscard]] FlushAcquire beginFlush(size_t slotIndex, bool hasPendingWork) noexcept
        {
            assert(slotIndex < SlotCount);
            if (!hasPendingWork)
            {
                slabCursor = 0;
                return {};
            }

            ++flushCount;
            TransferSlotState& slot = slots[slotIndex];
            if (!slot.initialized || slot.inUse)
            {
                if (slot.inUse)
                    ++retiredCount;
                slot.initialized = true;
                slot.inUse = true;
                slot.needsReset = false;
                ++slot.generation;
                ++allocationCount;
                return FlushAcquire{ true, true, false, slot.generation };
            }

            slot.inUse = true;
            const bool doReset = slot.needsReset;
            slot.needsReset = false;
            ++reuseCount;
            return FlushAcquire{ true, false, doReset, slot.generation };
        }

        void endFlush(size_t slotIndex, FlushWaitResult result) noexcept
        {
            assert(slotIndex < SlotCount);
            TransferSlotState& slot = slots[slotIndex];
            if (result == FlushWaitResult::Timeout)
            {
                slot.initialized = false;
                slot.inUse = false;
                slot.needsReset = false;
                ++retiredCount;
            }
            else
            {
                slot.inUse = false;
                slot.needsReset = true;
            }

            slabCursor = 0;
        }

        void markSlotRetired(size_t slotIndex) noexcept
        {
            assert(slotIndex < SlotCount);
            TransferSlotState& slot = slots[slotIndex];
            if (slot.initialized || slot.inUse)
                ++retiredCount;
            slot.initialized = false;
            slot.inUse = false;
            slot.needsReset = false;
            slabCursor = 0;
        }

        void resetAllSlots() noexcept
        {
            for (TransferSlotState& slot : slots)
                slot = TransferSlotState{};
            slabCursor = 0;
            flushCount = 0;
        }
    };
}
