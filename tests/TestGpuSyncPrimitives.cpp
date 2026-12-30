#include "doctest.h"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include "Graphics/Renderer/core/Framequeue.h"
#include "Graphics/Renderer/RenderInterfaceImpl.h"

#if __has_include("Graphics/Renderer/core/GpuEpochTracker.h")
#include "Graphics/Renderer/core/GpuEpochTracker.h"
#define ZERO_HAS_GPU_EPOCH_TRACKER 1
#else
#define ZERO_HAS_GPU_EPOCH_TRACKER 0
#endif

TEST_CASE("FrameQueue::TryPush releases semaphore permit when enqueue fails")
{
    Zero::FrameQueue queue(1);
    Zero::FrameData f1{};
    Zero::FrameData f2{};

    queue.Push(&f1);

    CHECK_FALSE(queue.TryPush(&f2));
    CHECK(queue.TryAdquire());

    Zero::FrameData* out = nullptr;
    REQUIRE(queue.Pop(out));
    CHECK(out == &f1);
    queue.FrameConsumed();
}

TEST_CASE("GpuEpochTracker advances completedEpoch contiguously without skipping unsignaled slots")
{
#if ZERO_HAS_GPU_EPOCH_TRACKER
    const uint64_t epochs[3] = { 10, 11, 12 };
    const bool signaledA[3] = { true, false, true };
    CHECK(Zero::ComputeSafeCompletedEpoch(9, epochs, signaledA) == 10);

    const bool signaledB[3] = { true, true, false };
    CHECK(Zero::ComputeSafeCompletedEpoch(9, epochs, signaledB) == 11);

    const bool signaledC[3] = { true, true, true };
    CHECK(Zero::ComputeSafeCompletedEpoch(9, epochs, signaledC) == 12);

    const bool signaledD[3] = { false, true, true };
    CHECK(Zero::ComputeSafeCompletedEpoch(9, epochs, signaledD) == 9);
    CHECK(Zero::ComputeSafeCompletedEpoch(12, epochs, signaledA) == 12);
#else
    REQUIRE_MESSAGE(false, "GpuEpochTracker.h missing — completedEpoch multi-slot polling not implemented");
#endif
}

TEST_CASE("GpuEpochTracker skips fence wait when slot was already recycled or completed")
{
#if ZERO_HAS_GPU_EPOCH_TRACKER
    const uint64_t frameEpochs[3] = { 7, 8, 9 };
    CHECK_FALSE(Zero::ShouldWaitForBufferSlot(6, 0, 6, frameEpochs));
    CHECK_FALSE(Zero::ShouldWaitForBufferSlot(5, 0, 4, frameEpochs));
    CHECK(Zero::ShouldWaitForBufferSlot(7, 0, 6, frameEpochs));
    CHECK(Zero::ShouldWaitForBufferSlot(8, 1, 7, frameEpochs));
    CHECK_FALSE(Zero::ShouldWaitForBufferSlot(9, 5, 6, frameEpochs));
#else
    REQUIRE_MESSAGE(false, "GpuEpochTracker.h missing — UpdateBuffer recycled-slot guard not implemented");
#endif
}

TEST_CASE("DeferredDestroyEntry waits for both GPU submits, completedEpoch, and activeHostAccess pin")
{
#if ZERO_HAS_GPU_EPOCH_TRACKER
    Zero::DeferredDestroyEntry entry{ 1u, 0u, 3u, 0u };
    CHECK_FALSE(Zero::CanReclaimDeferredDestroy(entry, 100u, 0u, false));

    Zero::AdvanceDeferredDestroySubmits(std::span<Zero::DeferredDestroyEntry>(&entry, 1u), 10u);
    CHECK(entry.pendingQueueSubmits == 2u);
    CHECK_FALSE(Zero::CanReclaimDeferredDestroy(entry, 100u, 0u, false));

    Zero::AdvanceDeferredDestroySubmits(std::span<Zero::DeferredDestroyEntry>(&entry, 1u), 11u);
    Zero::AdvanceDeferredDestroySubmits(std::span<Zero::DeferredDestroyEntry>(&entry, 1u), 12u);
    CHECK(entry.pendingQueueSubmits == 0u);
    CHECK(entry.retireFenceEpoch == 12u);

    CHECK_FALSE(Zero::CanReclaimDeferredDestroy(entry, 11u, 0u, false));
    CHECK_FALSE(Zero::CanReclaimDeferredDestroy(entry, 12u, 1u, false));
    CHECK(Zero::CanReclaimDeferredDestroy(entry, 12u, 0u, false));
    CHECK(Zero::CanReclaimDeferredDestroy(entry, 0u, 0u, true));
#else
    REQUIRE_MESSAGE(false, "GpuEpochTracker.h missing — epoch-gated deferred destroys not implemented");
#endif
}
