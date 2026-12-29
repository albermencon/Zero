#include "doctest.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#if __has_include("Graphics/Renderer/core/StagingSlabState.h")
#include "Graphics/Renderer/core/StagingSlabState.h"
#define ZERO_HAS_STAGING_SLAB_STATE 1
#else
#define ZERO_HAS_STAGING_SLAB_STATE 0
#endif

namespace
{
    struct FakeGpuHandle
    {
        uint64_t id = 0;
        std::vector<uint8_t> payload;
        bool valid = false;

        FakeGpuHandle() = default;
        explicit FakeGpuHandle(uint64_t handleId)
            : id(handleId)
            , payload(256, 0xAB)
            , valid(true)
        {
        }

        void reset() noexcept
        {
            if (!payload.empty())
                payload[0] = 0;
        }
    };

    struct BaselineSlabState
    {
        size_t slabCursor = 0;
        size_t slabSize = 32 * 1024 * 1024;
        uint32_t flushCount = 0;
        uint64_t allocCount = 0;
        uint64_t reuseCount = 0;
        uint64_t nextHandleId = 1;

        void flush(bool hasPendingWork, int waitResult)
        {
            if (!hasPendingWork)
            {
                slabCursor = 0;
                return;
            }
            ++flushCount;

            auto cmd = std::make_unique<FakeGpuHandle>(nextHandleId++);
            auto fence = std::make_unique<FakeGpuHandle>(nextHandleId++);
            allocCount += 2;

            cmd->reset();
            fence->reset();

            if (waitResult != 0)
            {
                if (waitResult == 2)
                {
                    (void)cmd.release();
                    (void)fence.release();
                }
                return;
            }

            slabCursor = 0;
        }
    };

    constexpr size_t kBurstFlushes = 1000;
    constexpr size_t kSlotCount = 3;
    constexpr size_t kSlabBytes = 32 * 1024 * 1024;
}

TEST_CASE("StagingSlabState multi-flush reuses per-slot cmd/fence with zero allocations after init")
{
#if ZERO_HAS_STAGING_SLAB_STATE
    Zero::StagingSlabState<kSlotCount> state(kSlabBytes);
    std::array<uint64_t, kSlotCount> slotHandles{};
    uint64_t nextId = 1;

    for (size_t i = 0; i < kSlotCount; ++i)
    {
        state.advanceCursor(1024);
        const auto acq = state.beginFlush(i, true);
        REQUIRE(acq.shouldFlush);
        CHECK(acq.needsAllocate);
        CHECK_FALSE(acq.needsReset);
        slotHandles[i] = nextId++;
        state.endFlush(i, Zero::FlushWaitResult::Success);
        CHECK(state.slabCursor == 0);
    }

    const uint64_t allocsAfterInit = state.allocationCount;
    CHECK(allocsAfterInit == kSlotCount);
    CHECK(state.reuseCount == 0);

    for (size_t iter = 0; iter < 10; ++iter)
    {
        const size_t slot = iter % kSlotCount;
        state.advanceCursor(4096);
        const auto acq = state.beginFlush(slot, true);
        REQUIRE(acq.shouldFlush);
        CHECK_FALSE(acq.needsAllocate);
        CHECK(acq.needsReset);
        CHECK(slotHandles[slot] == slot + 1);
        state.endFlush(slot, Zero::FlushWaitResult::Success);
        CHECK(state.slabCursor == 0);
    }

    CHECK(state.allocationCount == allocsAfterInit);
    CHECK(state.reuseCount == 10);
    CHECK(state.flushCount == kSlotCount + 10);
#else
    BaselineSlabState baseline;
    for (size_t iter = 0; iter < kSlotCount + 10; ++iter)
    {
        baseline.slabCursor += 4096;
        baseline.flush(true, 0);
    }
    CHECK(baseline.allocCount == kSlotCount);
#endif
}

TEST_CASE("StagingSlabState resets slabCursor and retires slot on wait timeout or error")
{
#if ZERO_HAS_STAGING_SLAB_STATE
    Zero::StagingSlabState<kSlotCount> state(kSlabBytes);

    state.advanceCursor(16 * 1024 * 1024);
    const auto first = state.beginFlush(0, true);
    REQUIRE(first.shouldFlush);
    CHECK(first.needsAllocate);
    const uint64_t genBeforeTimeout = first.generation;

    state.endFlush(0, Zero::FlushWaitResult::Timeout);
    CHECK(state.slabCursor == 0);
    CHECK(state.retiredCount == 1);
    CHECK_FALSE(state.slots[0].initialized);
    CHECK_FALSE(state.slots[0].inUse);

    state.advanceCursor(8 * 1024 * 1024);
    const auto afterTimeout = state.beginFlush(0, true);
    REQUIRE(afterTimeout.shouldFlush);
    CHECK(afterTimeout.needsAllocate);
    CHECK_FALSE(afterTimeout.needsReset);
    CHECK(afterTimeout.generation > genBeforeTimeout);
    state.endFlush(0, Zero::FlushWaitResult::Success);
    CHECK(state.slabCursor == 0);

    state.advanceCursor(12 * 1024 * 1024);
    const auto beforeError = state.beginFlush(1, true);
    REQUIRE(beforeError.shouldFlush);
    state.endFlush(1, Zero::FlushWaitResult::Error);
    CHECK(state.slabCursor == 0);
    CHECK_FALSE(state.slots[1].inUse);
#else
    BaselineSlabState baseline;
    baseline.slabCursor = 16 * 1024 * 1024;
    baseline.flush(true, 2);
    CHECK(baseline.slabCursor == 0);

    baseline.slabCursor = 12 * 1024 * 1024;
    baseline.flush(true, 1);
    CHECK(baseline.slabCursor == 0);
#endif
}

TEST_CASE("StagingSlabState empty flush resets cursor without incrementing flushCount or allocating")
{
#if ZERO_HAS_STAGING_SLAB_STATE
    Zero::StagingSlabState<kSlotCount> state(kSlabBytes);
    state.advanceCursor(2048);

    const auto acq = state.beginFlush(0, false);
    CHECK_FALSE(acq.shouldFlush);
    CHECK(state.slabCursor == 0);
    CHECK(state.flushCount == 0);
    CHECK(state.allocationCount == 0);
    CHECK(state.reuseCount == 0);
#else
    BaselineSlabState baseline;
    baseline.slabCursor = 2048;
    baseline.flush(false, 0);
    CHECK(baseline.slabCursor == 0);
    CHECK(baseline.flushCount == 0);
    CHECK(baseline.allocCount == 0);
#endif
}

TEST_CASE("StagingSlabState burst benchmark 1000 overflows baseline vs pooled")
{
    using Clock = std::chrono::steady_clock;
    using Microseconds = std::chrono::duration<double, std::micro>;

    volatile uint64_t sink = 0;

    BaselineSlabState baseline;
    const auto bStart = Clock::now();
    for (size_t i = 0; i < kBurstFlushes; ++i)
    {
        baseline.slabCursor += 64 * 1024;
        if (!false)
        {
            auto cmd = std::make_unique<FakeGpuHandle>(baseline.nextHandleId++);
            auto fence = std::make_unique<FakeGpuHandle>(baseline.nextHandleId++);
            baseline.allocCount += 2;
            baseline.flushCount += 1;
            cmd->reset();
            fence->reset();
            sink = sink + cmd->id + fence->id;
            baseline.slabCursor = 0;
        }
    }
    const double baselineUs = Microseconds(Clock::now() - bStart).count();

#if ZERO_HAS_STAGING_SLAB_STATE
    Zero::StagingSlabState<kSlotCount> pooled(kSlabBytes);
    struct SlotRes
    {
        std::unique_ptr<FakeGpuHandle> cmd;
        std::unique_ptr<FakeGpuHandle> fence;
    };
    std::array<SlotRes, kSlotCount> pool{};
    uint64_t nextId = 1;

    const auto oStart = Clock::now();
    for (size_t i = 0; i < kBurstFlushes; ++i)
    {
        const size_t slot = i % kSlotCount;
        pooled.advanceCursor(64 * 1024);
        const auto acq = pooled.beginFlush(slot, true);
        if (acq.needsAllocate)
        {
            pool[slot].cmd = std::make_unique<FakeGpuHandle>(nextId++);
            pool[slot].fence = std::make_unique<FakeGpuHandle>(nextId++);
        }
        else if (acq.needsReset)
        {
            pool[slot].cmd->reset();
            pool[slot].fence->reset();
        }
        sink = sink + pool[slot].cmd->id + pool[slot].fence->id;
        pooled.endFlush(slot, Zero::FlushWaitResult::Success);
    }
    const double pooledUs = Microseconds(Clock::now() - oStart).count();

    std::printf(
        "[StagingSlabBench] baseline: %.2f us (%llu allocs) | pooled: %.2f us (%llu slot allocs, %llu reuses) | speedup: %.2fx\n",
        baselineUs,
        static_cast<unsigned long long>(baseline.allocCount),
        pooledUs,
        static_cast<unsigned long long>(pooled.allocationCount),
        static_cast<unsigned long long>(pooled.reuseCount),
        pooledUs > 0.0 ? (baselineUs / pooledUs) : 0.0);

    CHECK(pooled.allocationCount == kSlotCount);
    CHECK(pooled.reuseCount == kBurstFlushes - kSlotCount);
    CHECK(pooled.slabCursor == 0);
    CHECK(pooled.flushCount == kBurstFlushes);
#else
    std::printf(
        "[StagingSlabBench] BASELINE ONLY: %.2f us (%llu allocs)\n",
        baselineUs,
        static_cast<unsigned long long>(baseline.allocCount));
    CHECK(baseline.allocCount == kSlotCount * 2);
#endif
    (void)sink;
}
