#include "doctest.h"

#include <cstdint>
#include <random>
#include <vector>

#include "Graphics/Renderer/core/FrameRingArena.h"
#define ZERO_HAS_FRAME_RING_ARENA 1

TEST_CASE("FrameRingArena respects alignment and wraps without overlapping live ranges")
{
#if ZERO_HAS_FRAME_RING_ARENA
    Zero::FrameRingArena arena;
    arena.Init(256u, 16u);

    const auto a = arena.Allocate(48u, 16u);
    REQUIRE(a.IsValid());
    CHECK(a.offset == 0u);
    CHECK(a.offset % 16u == 0u);

    const auto b = arena.Allocate(100u, 64u);
    REQUIRE(b.IsValid());
    CHECK(b.offset == 64u);
    CHECK(b.offset % 64u == 0u);
    CHECK(b.consumedBytes == 16u + 100u);

    arena.SealFrame(a.consumedBytes + b.consumedBytes, 10u);

    // Remaining space at tail is 256 - 164 = 92 bytes; request 128 bytes -> must return overflow.
    const auto overflow = arena.Allocate(128u, 16u);
    CHECK_FALSE(overflow.IsValid());

    // Request 80 bytes -> fits at 176..256.
    const auto c = arena.Allocate(80u, 16u);
    REQUIRE(c.IsValid());
    CHECK(c.offset == 176u);
    arena.SealFrame(c.consumedBytes, 11u);

    // Before epoch 10 completes, ring cannot wrap.
    arena.ReclaimCompleted(9u);
    CHECK_FALSE(arena.Allocate(64u, 16u).IsValid());

    // After epoch 10 completes, [0, 164) is free; 64 bytes wraps to offset 0.
    arena.ReclaimCompleted(10u);
    const auto d = arena.Allocate(64u, 16u);
    REQUIRE(d.IsValid());
    CHECK(d.offset == 0u);
    arena.SealFrame(d.consumedBytes, 12u);

    arena.ReclaimCompleted(11u);
    CHECK(arena.UsedBytes() == d.consumedBytes);
    arena.ReclaimCompleted(12u);
    CHECK(arena.UsedBytes() == 0u);
    CHECK(arena.HeadOffset() == 0u);
#else
    REQUIRE_MESSAGE(false, "FrameRingArena.h missing — epoch-gated CPUtoGPU ring arena not implemented");
#endif
}

TEST_CASE("FrameRingArena rejects requests larger than capacity and resets cleanly")
{
#if ZERO_HAS_FRAME_RING_ARENA
    Zero::FrameRingArena arena;
    arena.Init(512u, 64u);

    CHECK_FALSE(arena.Allocate(0u, 16u).IsValid());
    CHECK_FALSE(arena.Allocate(1024u, 16u).IsValid());

    const auto a = arena.Allocate(10u, 1u);
    REQUIRE(a.IsValid());
    CHECK(a.offset == 0u);
    const auto b = arena.Allocate(10u, 1u);
    REQUIRE(b.IsValid());
    CHECK(b.offset == 64u);

    arena.Reset();
    CHECK(arena.UsedBytes() == 0u);
    CHECK(arena.HeadOffset() == 0u);
    CHECK(arena.TailOffset() == 0u);
#else
    REQUIRE_MESSAGE(false, "FrameRingArena.h missing — capacity/reset guards not implemented");
#endif
}

TEST_CASE("FrameRingArena handles skipped-frame epoch sealing and randomized wraparound without overlap")
{
#if ZERO_HAS_FRAME_RING_ARENA
    constexpr uint64_t kCap = 1024u;
    constexpr uint64_t kMinAlign = 16u;
    Zero::FrameRingArena arena;
    arena.Init(kCap, kMinAlign);

    struct LiveRange
    {
        uint64_t offset;
        uint64_t size;
        uint64_t epoch;
    };
    std::vector<LiveRange> live;
    std::mt19937 rng(0xC0FFEE42u);
    std::uniform_int_distribution<uint64_t> sizeDist(16u, 320u);
    std::uniform_int_distribution<int> alignShiftDist(4, 7);
    std::uniform_int_distribution<int> skipDist(0, 4);

    uint64_t submittedEpoch = 1u;
    uint64_t completedEpoch = 0u;
    for (int step = 0; step < 2000; ++step)
    {
        if (completedEpoch + 1u <= submittedEpoch && (step % 3 == 0))
        {
            ++completedEpoch;
            arena.ReclaimCompleted(completedEpoch);
            std::erase_if(live, [&](const LiveRange& r) { return r.epoch <= completedEpoch; });
        }

        const bool skipped = (skipDist(rng) == 0);
        const uint64_t targetEpoch = skipped ? submittedEpoch : ++submittedEpoch;
        uint64_t frameBytes = 0u;

        const int allocCount = 1 + (step % 3);
        for (int k = 0; k < allocCount; ++k)
        {
            const uint64_t sz = sizeDist(rng);
            const uint64_t align = 1ull << alignShiftDist(rng);
            const auto alloc = arena.Allocate(sz, align);
            if (!alloc.IsValid())
                continue;

            CHECK(alloc.offset % align == 0u);
            CHECK(alloc.offset + sz <= kCap);
            for (const auto& existing : live)
            {
                const bool overlaps =
                    alloc.offset < existing.offset + existing.size &&
                    existing.offset < alloc.offset + sz;
                REQUIRE_FALSE(overlaps);
            }
            live.push_back({ alloc.offset, sz, targetEpoch });
            frameBytes += alloc.consumedBytes;
        }
        if (frameBytes > 0u)
            arena.SealFrame(frameBytes, targetEpoch);

        REQUIRE(arena.UsedBytes() <= kCap);
        if (arena.UsedBytes() < kCap)
            REQUIRE(arena.HeadOffset() == (arena.TailOffset() + arena.UsedBytes()) % kCap);
    }

    arena.ReclaimCompleted(submittedEpoch);
    CHECK(arena.UsedBytes() == 0u);
    CHECK(arena.HeadOffset() == 0u);
#else
    REQUIRE_MESSAGE(false, "FrameRingArena.h missing — stress/wraparound invariant not implemented");
#endif
}
