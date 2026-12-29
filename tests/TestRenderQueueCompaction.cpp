#ifdef RQC_STANDALONE
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#endif
#include <doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <vector>

#if !defined(RQC_BASELINE)
#include "Graphics/Renderer/core/RenderQueueCompaction.h"
#endif

namespace
{
    struct FakeDeferredDestroy
    {
        uint32_t handleValue = 0;
        uint32_t type = 0;
        uint32_t frameCountdown = 0;
    };

    struct FakeRetiredTexture
    {
        uint32_t handleId = 0;
        uint32_t pendingQueueSubmits = 0;
        uint64_t retireFenceEpoch = 0;
    };

    struct FakeTextureOp
    {
        uint32_t handleId = 0;
        uint32_t seq = 0;
        uint32_t payload = 0;
    };

    size_t BaselineEraseDeferred(std::vector<FakeDeferredDestroy>& items)
    {
        size_t removed = 0;
        for (auto it = items.begin(); it != items.end(); )
        {
            if (it->frameCountdown > 0)
            {
                --it->frameCountdown;
                ++it;
                continue;
            }
            ++removed;
            it = items.erase(it);
        }
        return removed;
    }

    size_t BaselineRemoveIfCarried(
        std::vector<FakeTextureOp>& carried,
        const std::vector<uint32_t>& destroyedHandles)
    {
        const size_t before = carried.size();
        for (uint32_t handle : destroyedHandles)
        {
            carried.erase(
                std::remove_if(carried.begin(), carried.end(),
                    [handle](const FakeTextureOp& op) {
                        return op.handleId == handle;
                    }),
                carried.end()
            );
        }
        return before - carried.size();
    }

    struct FakeTextureMeta
    {
        uint32_t generation = 1;
        bool alive = true;
        uint32_t mipLevels = 0;
        uint64_t stagedUpdates = 0;
        std::array<uint32_t, 16> storageBindlessIndices{};
    };

    struct FakeCreateCommit
    {
        uint32_t index = 0;
        uint32_t generation = 0;
        uint32_t mipLevels = 0;
        std::array<uint32_t, 16> storageBindlessIndices{};
    };

    struct FakeUpdateCommit
    {
        uint32_t index = 0;
        uint32_t generation = 0;
    };

    uint32_t SimulateLockBatching(
        uint32_t createCount,
        uint32_t updateCount,
        std::vector<FakeTextureMeta>& meta)
    {
        uint32_t commitLockAcquisitions = 0;
#if defined(RQC_BASELINE)
        for (uint32_t i = 0; i < createCount; ++i)
        {
            ++commitLockAcquisitions;
            auto& m = meta[i];
            if (m.alive && m.generation == 1)
            {
                for (uint32_t mip = 0; mip < 16; ++mip)
                    m.storageBindlessIndices[mip] = mip < 4 ? (100u + mip) : UINT32_MAX;
                m.mipLevels = 4;
            }
        }
        for (uint32_t i = 0; i < updateCount; ++i)
        {
            ++commitLockAcquisitions;
            auto& m = meta[i % meta.size()];
            if (m.alive && m.generation == 1)
                ++m.stagedUpdates;
        }
#else
        std::vector<FakeCreateCommit> createCommits;
        std::vector<FakeUpdateCommit> updateCommits;
        createCommits.reserve(createCount);
        updateCommits.reserve(updateCount);

        for (uint32_t i = 0; i < createCount; ++i)
        {
            FakeCreateCommit c{};
            c.index = i;
            c.generation = 1;
            c.mipLevels = 4;
            for (uint32_t mip = 0; mip < 16; ++mip)
                c.storageBindlessIndices[mip] = mip < 4 ? (100u + mip) : UINT32_MAX;
            createCommits.push_back(c);
        }
        for (uint32_t i = 0; i < updateCount; ++i)
        {
            updateCommits.push_back({ i % static_cast<uint32_t>(meta.size()), 1 });
        }

        if (!createCommits.empty() || !updateCommits.empty())
        {
            ++commitLockAcquisitions;
            for (const auto& c : createCommits)
            {
                auto& m = meta[c.index];
                if (m.alive && m.generation == c.generation)
                {
                    m.storageBindlessIndices = c.storageBindlessIndices;
                    m.mipLevels = c.mipLevels;
                }
            }
            for (const auto& u : updateCommits)
            {
                auto& m = meta[u.index];
                if (m.alive && m.generation == u.generation)
                    ++m.stagedUpdates;
            }
        }
#endif
        return commitLockAcquisitions;
    }

    template <typename Fn>
    double MeasureUs(Fn&& fn, int iterations = 200)
    {
        using Clock = std::chrono::steady_clock;
        double bestUs = 1e18;
        for (int i = 0; i < iterations; ++i)
        {
            const auto t0 = Clock::now();
            fn();
            const auto t1 = Clock::now();
            const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
            if (us < bestUs) bestUs = us;
        }
        return bestUs;
    }
}

TEST_CASE("Deferred destroy compaction correctness")
{
    std::vector<FakeDeferredDestroy> items;
    items.reserve(10);
    for (uint32_t i = 0; i < 10; ++i)
    {
        items.push_back({ i + 1, i % 3, (i % 2 == 0) ? 0u : 2u });
    }

#if defined(RQC_BASELINE)
    const size_t removed = BaselineEraseDeferred(items);
#else
    const size_t removed = Zero::CompactUnorderedIf(items, [](FakeDeferredDestroy& item) {
        if (item.frameCountdown > 0)
        {
            --item.frameCountdown;
            return false;
        }
        return true;
    });
#endif

    CHECK(removed == 5);
    CHECK(items.size() == 5);
    for (const auto& item : items)
    {
        CHECK(item.frameCountdown == 1);
        CHECK((item.handleValue % 2) == 0);
    }
}

TEST_CASE("Order-preserving compaction and batch destroy filtering correctness")
{
    std::vector<FakeTextureOp> carried;
    for (uint32_t i = 0; i < 12; ++i)
    {
        carried.push_back({ i % 4, i, i * 10 });
    }
    const std::vector<uint32_t> destroyed = { 1, 3, 99 };

#if defined(RQC_BASELINE)
    const size_t removed = BaselineRemoveIfCarried(carried, destroyed);
#else
    Zero::FlatKeySet scratch;
    const size_t removed = Zero::FilterByRemovedKeys(
        carried,
        destroyed,
        scratch,
        [](const FakeTextureOp& op) { return op.handleId; });
#endif

    CHECK(removed == 6);
    CHECK(carried.size() == 6);
    std::vector<uint32_t> expectedSeq = { 0, 2, 4, 6, 8, 10 };
    for (size_t i = 0; i < carried.size(); ++i)
    {
        CHECK(carried[i].seq == expectedSeq[i]);
        CHECK(carried[i].handleId != 1);
        CHECK(carried[i].handleId != 3);
    }
}

#if !defined(RQC_BASELINE)
TEST_CASE("CompactOrderedIf preserves relative order and handles edge cases")
{
    std::vector<int> emptyVec;
    CHECK(Zero::CompactOrderedIf(emptyVec, [](int v) { return v == 0; }) == 0);

    std::vector<int> nums = { 1, 2, 3, 4, 5, 6, 7, 8 };
    const size_t removed = Zero::CompactOrderedIf(nums, [](int v) { return (v % 2) == 0; });
    CHECK(removed == 4);
    REQUIRE(nums.size() == 4);
    CHECK(nums[0] == 1);
    CHECK(nums[1] == 3);
    CHECK(nums[2] == 5);
    CHECK(nums[3] == 7);
}
#endif

TEST_CASE("Texture queue lock batching count")
{
    constexpr uint32_t kCreates = 64;
    constexpr uint32_t kUpdates = 128;
    std::vector<FakeTextureMeta> meta(kCreates);

    const uint32_t lockCount = SimulateLockBatching(kCreates, kUpdates, meta);
    CHECK(meta[0].mipLevels == 4);
    CHECK(meta[0].storageBindlessIndices[0] == 100u);
    CHECK(meta[0].stagedUpdates == 2);
    CHECK(lockCount == 1);
}

TEST_CASE("Benchmarks: compaction and batch destroy filtering")
{
    constexpr size_t kDeferredCount = 2048;
    constexpr size_t kCarriedCount = 512;
    constexpr size_t kDestroyCount = 256;

    std::vector<FakeDeferredDestroy> deferredTemplate;
    deferredTemplate.reserve(kDeferredCount);
    for (size_t i = 0; i < kDeferredCount; ++i)
    {
        deferredTemplate.push_back({ static_cast<uint32_t>(i), static_cast<uint32_t>(i % 3), (i % 2 == 0) ? 0u : 1u });
    }

    std::vector<FakeTextureOp> carriedTemplate;
    carriedTemplate.reserve(kCarriedCount);
    for (size_t i = 0; i < kCarriedCount; ++i)
    {
        carriedTemplate.push_back({ static_cast<uint32_t>(i % 384), static_cast<uint32_t>(i), static_cast<uint32_t>(i) });
    }

    std::vector<uint32_t> destroyed;
    destroyed.reserve(kDestroyCount);
    for (size_t i = 0; i < kDestroyCount; ++i)
    {
        destroyed.push_back(static_cast<uint32_t>(i));
    }

    std::vector<FakeDeferredDestroy> deferredWork;
    deferredWork.reserve(kDeferredCount);
    std::vector<FakeTextureOp> carriedWork;
    carriedWork.reserve(kCarriedCount);

    volatile size_t sink = 0;

#if defined(RQC_BASELINE)
    const double deferredUs = MeasureUs([&] {
        deferredWork = deferredTemplate;
        sink += BaselineEraseDeferred(deferredWork);
    }, 100);

    const double filterUs = MeasureUs([&] {
        carriedWork = carriedTemplate;
        sink += BaselineRemoveIfCarried(carriedWork, destroyed);
    }, 100);

    std::cout << "[BASELINE] DeferredDestroy erase(it) (" << kDeferredCount << " items): " << deferredUs << " us\n";
    std::cout << "[BASELINE] CarriedOps remove_if x " << kDestroyCount << " (" << kCarriedCount << " carried): " << filterUs << " us\n";
#else
    Zero::FlatKeySet scratch;
    scratch.Reset(kDestroyCount);

    const double deferredUs = MeasureUs([&] {
        deferredWork = deferredTemplate;
        sink += Zero::CompactUnorderedIf(deferredWork, [](FakeDeferredDestroy& item) {
            if (item.frameCountdown > 0)
            {
                --item.frameCountdown;
                return false;
            }
            return true;
        });
    }, 100);

    const double filterUs = MeasureUs([&] {
        carriedWork = carriedTemplate;
        sink += Zero::FilterByRemovedKeys(
            carriedWork,
            destroyed,
            scratch,
            [](const FakeTextureOp& op) { return op.handleId; });
    }, 100);

    std::cout << "[OPTIMIZED] DeferredDestroy swap-and-pop (" << kDeferredCount << " items): " << deferredUs << " us\n";
    std::cout << "[OPTIMIZED] CarriedOps batch filter O(C+D) (" << kCarriedCount << " carried x " << kDestroyCount << " destroys): " << filterUs << " us\n";
#endif

    CHECK(sink > 0);
}
