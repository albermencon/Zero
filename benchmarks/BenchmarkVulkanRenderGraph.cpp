#include "../tests/support/VulkanGraphWorkloads.h"
#include <benchmark/benchmark.h>
#include <chrono>

namespace
{
    using Zero::RG::Stress::VulkanFrames;
    using Clock = std::chrono::steady_clock;

    struct Samples {
        std::vector<double> submit;
        uint64_t latest = 0, count = 0, timestamps = 0;
        double record = 0, fence = 0, gpu = 0;

        void collect(const Zero::RHI::FrameTimingStats& t) {
            // The producer can see the same completed frame more than once.
            if (t.frameIndex == latest) return;
            latest = t.frameIndex;
            ++count;
            record += t.cpuRenderRecordMs;
            fence += t.cpuFenceWaitMs;
            if (t.timestampsSupported && t.gpuFrameMs > 0) {
                ++timestamps;
                gpu += t.gpuFrameMs;
            }
        }

        void report(benchmark::State& s, VulkanFrames& f) {
            const auto stats = f.ri.GetRenderGraphStats();
            s.counters["peak_bytes"] = double(stats.peakTransientBytes);
            s.counters["image_allocs"] = double(stats.transientImageAllocations);
            s.counters["barriers"] = stats.lastBarrierCount;
            s.counters["scopes"] = stats.lastScopeCount;
            if (count) {
                s.counters["record_us"] = record * 1000 / count;
                s.counters["fence_us"] = fence * 1000 / count;
                s.counters["samples"] = double(count);
            }
            if (timestamps) s.counters["gpu_us"] = gpu * 1000 / timestamps;
            if (submit.empty()) return;
            std::ranges::sort(submit);
            for (size_t pct : {50, 95, 99})
                s.counters["submit_p" + std::to_string(pct) + "_us"] = submit[(submit.size() * pct - 1) / 100];
        }
    };

    enum class Stream { Churn, History, Pressure };

    void stream(benchmark::State& s, Stream mode) {
        VulkanFrames f;
        auto capacity = f.ri.GetRenderGraphStats().transientStoragePerSlot;
        if (!f.ready() || !capacity) {
            s.SkipWithError("Requires Vulkan storage images and sampled scene depth");
            return;
        }
        const bool temporal = mode == Stream::History;
        std::vector<Zero::TextureHandle> images;
        if (temporal) {
            images = f.allocate(2);
            if (!f.ri.IsReady(images[0]) || !f.ri.IsReady(images[1])) {
                s.SkipWithError("History allocation failed");
                return;
            }
        }
        Samples samples;
        uint32_t i = 0;
        constexpr uint32_t period = 97;
        samples.submit.reserve(temporal ? 10000 : 512);
        samples.latest = f.ri.GetFrameTimings().frameIndex;
        for (auto _ : s) {
            const auto t = Clock::now();
            if (temporal) f.history(images, i, period);
            else if (mode == Stream::Churn) f.churn(i, 1 + i % std::min(capacity, 6u));
            else f.churn(1, std::min(capacity, 16u));
            samples.submit.push_back(std::chrono::duration<double, std::micro>(Clock::now() - t).count());
            samples.collect(f.ri.GetFrameTimings());
            ++i;
        }
        f.renderer.WaitIdle();
        samples.collect(f.ri.GetFrameTimings());
        samples.report(s, f);
        if (f.ri.GetRenderGraphStats().fallbackCount)
            s.SkipWithError("Unexpected fallback");
        if (temporal) {
            if (i && !f.verify(images[(i - 1) % 2], 1 + (i - 1) % period))
                s.SkipWithError("History readback mismatch");
            f.release(images);
        }
    }

    void BM_RenderGraphVulkanTransientChurn(benchmark::State& s) { stream(s, Stream::Churn); }
    void BM_RenderGraphVulkanHistoryPingPong(benchmark::State& s) { stream(s, Stream::History); }
    void BM_RenderGraphVulkanBackpressure(benchmark::State& s) { stream(s, Stream::Pressure); }

    void BM_RenderGraphVulkanDescriptorSaturation(benchmark::State& s) {
        VulkanFrames f;
        if (!f.ready()) {
            s.SkipWithError("Requires Vulkan storage images and sampled scene depth");
            return;
        }
        for (auto _ : s) {
            if (!f.saturate(false)) {
                s.SkipWithError("Descriptor exhaustion or recovery failed");
                break;
            }
        }
        auto stats = f.ri.GetRenderGraphStats();
        s.counters["slots"] = stats.persistentStorageCapacity;
        s.counters["expected_fallbacks"] = double(stats.fallbackCount);
    }

    BENCHMARK(BM_RenderGraphVulkanTransientChurn)->Iterations(512)->UseRealTime()->Unit(benchmark::kMicrosecond);
    BENCHMARK(BM_RenderGraphVulkanHistoryPingPong)->Iterations(10000)->UseRealTime()->Unit(benchmark::kMicrosecond);
    BENCHMARK(BM_RenderGraphVulkanBackpressure)->Iterations(512)->UseRealTime()->Unit(benchmark::kMicrosecond);
    BENCHMARK(BM_RenderGraphVulkanDescriptorSaturation)->Iterations(3)->UseRealTime()->Unit(benchmark::kMillisecond);
}
