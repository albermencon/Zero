#include "doctest.h"
#include "Graphics/backend/Vulkan/VulkanTransferBatch.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace
{
    using Zero::PendingBufferCopy;
    using Zero::RecordBatchedBufferCopies;
    using Zero::TransferBatchResult;
    using Zero::TransferBatchScratch;

    VkBuffer MakeHandle(uintptr_t id)
    {
        return reinterpret_cast<VkBuffer>(id);
    }

    struct RecordedOp
    {
        bool isBarrier = false;
        VkBuffer src = VK_NULL_HANDLE;
        VkBuffer dst = VK_NULL_HANDLE;
        std::vector<VkBufferCopy> regions;
    };

    struct Recorder
    {
        std::vector<RecordedOp> ops;

        void recordCopy(VkBuffer src, VkBuffer dst, std::span<const VkBufferCopy> regions)
        {
            RecordedOp op{};
            op.isBarrier = false;
            op.src = src;
            op.dst = dst;
            op.regions.assign(regions.begin(), regions.end());
            ops.push_back(std::move(op));
        }

        void recordBarrier()
        {
            RecordedOp op{};
            op.isBarrier = true;
            ops.push_back(std::move(op));
        }
    };
}

TEST_CASE("VulkanTransferBatch coalesces contiguous copies for same src/dst pair")
{
    const VkBuffer staging = MakeHandle(1);
    const VkBuffer dst = MakeHandle(2);

    std::vector<PendingBufferCopy> copies = {
        { staging, dst, 0,   100, 64 },
        { staging, dst, 64,  164, 128 },
        { staging, dst, 192, 292, 32 },
    };

    TransferBatchScratch scratch;
    Recorder rec;
    const TransferBatchResult res = RecordBatchedBufferCopies(
        copies, staging, {}, scratch,
        [&](VkBuffer s, VkBuffer d, std::span<const VkBufferCopy> r) { rec.recordCopy(s, d, r); },
        [&]() { rec.recordBarrier(); }
    );

    CHECK(res.barrierCount == 0);
    CHECK(res.copyCommandCount == 1);
    CHECK(res.regionCount == 1);
    REQUIRE(rec.ops.size() == 1);
    CHECK(!rec.ops[0].isBarrier);
    REQUIRE(rec.ops[0].regions.size() == 1);
    CHECK(rec.ops[0].regions[0].srcOffset == 0);
    CHECK(rec.ops[0].regions[0].dstOffset == 100);
    CHECK(rec.ops[0].regions[0].size == 224);
}

TEST_CASE("VulkanTransferBatch groups non-contiguous same-pair copies into one copyBuffer command")
{
    const VkBuffer staging = MakeHandle(1);
    const VkBuffer dstA = MakeHandle(2);
    const VkBuffer dstB = MakeHandle(3);

    std::vector<PendingBufferCopy> copies = {
        { staging, dstA, 0,   0,    64 },
        { staging, dstB, 64,  0,    64 },
        { staging, dstA, 128, 512,  64 },
        { staging, dstB, 192, 1024, 64 },
        { staging, dstA, 256, 2048, 64 },
    };

    TransferBatchScratch scratch;
    Recorder rec;
    const TransferBatchResult res = RecordBatchedBufferCopies(
        copies, staging, {}, scratch,
        [&](VkBuffer s, VkBuffer d, std::span<const VkBufferCopy> r) { rec.recordCopy(s, d, r); },
        [&]() { rec.recordBarrier(); }
    );

    CHECK(res.barrierCount == 0);
    CHECK(res.copyCommandCount == 2);
    CHECK(res.regionCount == 5);
    REQUIRE(rec.ops.size() == 2);
}

TEST_CASE("VulkanTransferBatch preserves RAW, WAW, and WAR hazards with barriers")
{
    const VkBuffer staging = MakeHandle(1);
    const VkBuffer bufA = MakeHandle(2);
    const VkBuffer bufB = MakeHandle(3);
    const VkBuffer bufC = MakeHandle(4);

    SUBCASE("RAW hazard forces barrier")
    {
        std::vector<PendingBufferCopy> copies = {
            { staging, bufA, 0, 0, 128 },
            { bufA,    bufB, 64, 0, 64 },
        };
        TransferBatchScratch scratch;
        Recorder rec;
        const TransferBatchResult res = RecordBatchedBufferCopies(
            copies, staging, {}, scratch,
            [&](VkBuffer s, VkBuffer d, std::span<const VkBufferCopy> r) { rec.recordCopy(s, d, r); },
            [&]() { rec.recordBarrier(); }
        );
        CHECK(res.barrierCount == 1);
        REQUIRE(rec.ops.size() == 3);
        CHECK(rec.ops[1].isBarrier);
    }

    SUBCASE("WAW hazard forces barrier")
    {
        std::vector<PendingBufferCopy> copies = {
            { staging, bufA, 0,   0,  128 },
            { staging, bufA, 128, 64, 128 },
        };
        TransferBatchScratch scratch;
        Recorder rec;
        const TransferBatchResult res = RecordBatchedBufferCopies(
            copies, staging, {}, scratch,
            [&](VkBuffer s, VkBuffer d, std::span<const VkBufferCopy> r) { rec.recordCopy(s, d, r); },
            [&]() { rec.recordBarrier(); }
        );
        CHECK(res.barrierCount == 1);
        REQUIRE(rec.ops.size() == 3);
        CHECK(rec.ops[1].isBarrier);
    }

    SUBCASE("WAR hazard forces barrier")
    {
        std::vector<PendingBufferCopy> copies = {
            { bufA,    bufB, 0,   0, 128 },
            { staging, bufA, 128, 0, 128 },
        };
        TransferBatchScratch scratch;
        Recorder rec;
        const TransferBatchResult res = RecordBatchedBufferCopies(
            copies, staging, {}, scratch,
            [&](VkBuffer s, VkBuffer d, std::span<const VkBufferCopy> r) { rec.recordCopy(s, d, r); },
            [&]() { rec.recordBarrier(); }
        );
        CHECK(res.barrierCount == 1);
        REQUIRE(rec.ops.size() == 3);
        CHECK(rec.ops[1].isBarrier);
    }

    SUBCASE("Non-overlapping ranges stay in the same wave without barriers")
    {
        std::vector<PendingBufferCopy> copies = {
            { staging, bufA, 0,   0,   128 },
            { bufA,    bufB, 128, 0,   128 },
            { staging, bufC, 128, 0,   128 },
            { staging, bufA, 256, 256, 128 },
        };
        TransferBatchScratch scratch;
        Recorder rec;
        const TransferBatchResult res = RecordBatchedBufferCopies(
            copies, staging, {}, scratch,
            [&](VkBuffer s, VkBuffer d, std::span<const VkBufferCopy> r) { rec.recordCopy(s, d, r); },
            [&]() { rec.recordBarrier(); }
        );
        CHECK(res.barrierCount == 0);
        CHECK(res.copyCommandCount == 3);
    }
}

TEST_CASE("VulkanTransferBatch tracks graphSyncedBuffers for hasUnsyncedBufferTransfers")
{
    const VkBuffer staging = MakeHandle(1);
    const VkBuffer syncedA = MakeHandle(2);
    const VkBuffer syncedB = MakeHandle(3);
    const VkBuffer unsynced = MakeHandle(4);
    const VkBuffer syncedList[] = { syncedA, syncedB };

    TransferBatchScratch scratch;
    Recorder rec;

    {
        std::vector<PendingBufferCopy> copies = {
            { staging, syncedA, 0,  0, 64 },
            { staging, syncedB, 64, 0, 64 },
        };
        const TransferBatchResult res = RecordBatchedBufferCopies(
            copies, staging, syncedList, scratch,
            [&](VkBuffer s, VkBuffer d, std::span<const VkBufferCopy> r) { rec.recordCopy(s, d, r); },
            [&]() { rec.recordBarrier(); }
        );
        CHECK(!res.hasUnsyncedBufferTransfers);
    }

    {
        rec.ops.clear();
        std::vector<PendingBufferCopy> copies = {
            { staging, syncedA,  0,  0, 64 },
            { staging, unsynced, 64, 0, 64 },
        };
        const TransferBatchResult res = RecordBatchedBufferCopies(
            copies, staging, syncedList, scratch,
            [&](VkBuffer s, VkBuffer d, std::span<const VkBufferCopy> r) { rec.recordCopy(s, d, r); },
            [&]() { rec.recordBarrier(); }
        );
        CHECK(res.hasUnsyncedBufferTransfers);
    }
}

TEST_CASE("VulkanTransferBatch burst benchmark (1024 mixed contiguous and non-contiguous copies)")
{
    const VkBuffer staging = MakeHandle(1);
    const VkBuffer dstA = MakeHandle(2);
    const VkBuffer dstB = MakeHandle(3);

    std::vector<PendingBufferCopy> copies;
    copies.reserve(1024);

    VkDeviceSize stagingOff = 0;
    VkDeviceSize dstAOff = 0;
    VkDeviceSize dstBOff = 0;

    for (size_t i = 0; i < 1024; ++i)
    {
        const bool toA = (i & 1) == 0;
        const bool contiguous = (i % 4) < 2;
        if (toA)
        {
            if (!contiguous)
                dstAOff += 128;
            copies.push_back({ staging, dstA, stagingOff, dstAOff, 64 });
            stagingOff += 64;
            dstAOff += 64;
        }
        else
        {
            if (!contiguous)
                dstBOff += 128;
            copies.push_back({ staging, dstB, stagingOff, dstBOff, 64 });
            stagingOff += 64;
            dstBOff += 64;
        }
    }

    TransferBatchScratch scratch;
    // Warm up scratch allocations
    size_t warmupCopies = 0;
    size_t warmupRegions = 0;
    size_t warmupBarriers = 0;
    (void)RecordBatchedBufferCopies(
        copies, staging, {}, scratch,
        [&](VkBuffer, VkBuffer, std::span<const VkBufferCopy> r) { ++warmupCopies; warmupRegions += r.size(); },
        [&]() { ++warmupBarriers; }
    );

    constexpr int kIterations = 200;
    TransferBatchResult lastRes{};
    const auto t0 = std::chrono::steady_clock::now();
    for (int iter = 0; iter < kIterations; ++iter)
    {
        lastRes = RecordBatchedBufferCopies(
            copies, staging, {}, scratch,
            [&](VkBuffer, VkBuffer, std::span<const VkBufferCopy>) {},
            [&]() {}
        );
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double usPerIter = std::chrono::duration<double, std::micro>(t1 - t0).count() / kIterations;

    std::printf("[VulkanTransferBatch BURST] copies=1024 copyCommands=%zu regions=%zu barriers=%zu avg=%.2f us/iter\n",
                lastRes.copyCommandCount, lastRes.regionCount, lastRes.barrierCount, usPerIter);

    CHECK(lastRes.barrierCount == 0);
    CHECK(lastRes.copyCommandCount == 2);
}

TEST_CASE("VulkanTransferBatch contiguous burst coalesces to single region and skips zero-size copies")
{
    const VkBuffer staging = MakeHandle(1);
    const VkBuffer dst = MakeHandle(2);

    std::vector<PendingBufferCopy> copies;
    copies.reserve(1025);
    copies.push_back({ staging, dst, 0, 0, 0 });
    for (size_t i = 0; i < 1024; ++i)
        copies.push_back({ staging, dst, i * 64, i * 64, 64 });

    TransferBatchScratch scratch;
    Recorder rec;
    const TransferBatchResult res = RecordBatchedBufferCopies(
        copies, staging, {}, scratch,
        [&](VkBuffer s, VkBuffer d, std::span<const VkBufferCopy> r) { rec.recordCopy(s, d, r); },
        [&]() { rec.recordBarrier(); }
    );

    CHECK(res.barrierCount == 0);
    CHECK(res.copyCommandCount == 1);
    CHECK(res.regionCount == 1);
    REQUIRE(rec.ops.size() == 1);
    REQUIRE(rec.ops[0].regions.size() == 1);
    CHECK(rec.ops[0].regions[0].srcOffset == 0);
    CHECK(rec.ops[0].regions[0].dstOffset == 0);
    CHECK(rec.ops[0].regions[0].size == 1024 * 64);
}
