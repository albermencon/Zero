#include <benchmark/benchmark.h>

#include <cstdint>
#include "Graphics/Renderer/core/GpuEpochTracker.h"

#include "Graphics/Renderer/core/FrameRingArena.h"
#define ZERO_BENCH_HAS_FRAME_RING_ARENA 1

static void BM_ComputeSafeCompletedEpoch(benchmark::State& state)
{
    const uint64_t epochs[3] = { 100, 101, 102 };
    const bool signaled[3] = { true, true, false };
    uint64_t completed = 99;
    for (auto _ : state)
    {
        uint64_t res = Zero::ComputeSafeCompletedEpoch(completed, epochs, signaled);
        benchmark::DoNotOptimize(res);
    }
}
BENCHMARK(BM_ComputeSafeCompletedEpoch);

#if ZERO_BENCH_HAS_FRAME_RING_ARENA
static void BM_FrameRingArena_AllocSealReclaim(benchmark::State& state)
{
    Zero::FrameRingArena arena;
    arena.Init(4u * 1024u * 1024u, 64u);
    uint64_t epoch = 1u;
    for (auto _ : state)
    {
        auto a = arena.Allocate(304u, 64u);
        auto b = arena.Allocate(368u, 64u);
        auto c = arena.Allocate(80u, 64u);
        const uint64_t total = a.consumedBytes + b.consumedBytes + c.consumedBytes;
        benchmark::DoNotOptimize(a.offset);
        benchmark::DoNotOptimize(b.offset);
        benchmark::DoNotOptimize(c.offset);
        arena.SealFrame(total, epoch);
        if (epoch > 6u)
            arena.ReclaimCompleted(epoch - 6u);
        ++epoch;
    }
}
BENCHMARK(BM_FrameRingArena_AllocSealReclaim);
#endif
