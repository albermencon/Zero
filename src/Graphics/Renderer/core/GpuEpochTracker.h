#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace Zero
{
    struct DeferredDestroyEntry
    {
        uint32_t handleValue = 0;
        uint32_t type = 0;
        uint32_t pendingQueueSubmits = 0;
        uint64_t retireFenceEpoch = 0;
    };

    [[nodiscard]] inline uint64_t ComputeSafeCompletedEpoch(
        uint64_t currentCompleted,
        std::span<const uint64_t> slotEpochs,
        std::span<const bool> slotSignaled) noexcept
    {
        const size_t count = std::min(slotEpochs.size(), slotSignaled.size());
        uint64_t safe = currentCompleted;
        for (;;)
        {
            uint64_t smallestEpoch = 0;
            bool smallestSignaled = false;
            bool found = false;

            for (size_t i = 0; i < count; ++i)
            {
                const uint64_t epoch = slotEpochs[i];
                if (epoch == 0 || epoch <= safe)
                    continue;

                if (!found || epoch < smallestEpoch)
                {
                    smallestEpoch = epoch;
                    smallestSignaled = slotSignaled[i];
                    found = true;
                }
                else if (epoch == smallestEpoch && !slotSignaled[i])
                {
                    smallestSignaled = false;
                }
            }

            if (!found || !smallestSignaled)
                break;

            safe = smallestEpoch;
        }
        return safe;
    }

    [[nodiscard]] inline bool ShouldWaitForBufferSlot(
        uint64_t bufferEpoch,
        uint32_t bufferSlot,
        uint64_t completedEpoch,
        std::span<const uint64_t> frameEpochs) noexcept
    {
        if (bufferEpoch == 0 || bufferEpoch <= completedEpoch)
            return false;
        if (bufferSlot >= frameEpochs.size())
            return false;
        return frameEpochs[bufferSlot] == bufferEpoch;
    }

    inline void AdvanceDeferredDestroySubmits(
        std::span<DeferredDestroyEntry> entries,
        uint64_t lastSubmittedEpoch) noexcept
    {
        for (DeferredDestroyEntry& entry : entries)
        {
            if (entry.pendingQueueSubmits > 0)
            {
                --entry.pendingQueueSubmits;
                if (entry.pendingQueueSubmits == 0)
                    entry.retireFenceEpoch = lastSubmittedEpoch;
            }
        }
    }

    [[nodiscard]] inline bool CanReclaimDeferredDestroy(
        const DeferredDestroyEntry& entry,
        uint64_t completedEpoch,
        uint32_t activeHostAccess,
        bool forceDrainAll) noexcept
    {
        if (activeHostAccess != 0u)
            return false;
        return forceDrainAll || (entry.pendingQueueSubmits == 0u && completedEpoch >= entry.retireFenceEpoch);
    }
}
