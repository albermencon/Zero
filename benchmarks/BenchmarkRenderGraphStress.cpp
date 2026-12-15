#include "../tests/support/RenderGraphWorkloads.h"
#include <benchmark/benchmark.h>

namespace
{
    using namespace Zero::RG;
    using namespace Zero::RG::Stress;

    void report(benchmark::State& state, const Plan& plan) {
        size_t barriers = 0, batches = 0, scopes = 0;
        for (const auto& step : plan.steps) {
            barriers += step.barriers.size();
            batches += !step.barriers.empty();
            scopes += step.rendering;
        }
        state.counters["barriers"] = double(barriers);
        state.counters["batches"] = double(batches);
        state.counters["scopes"] = double(scopes);
        state.counters["live"] = double(std::ranges::count(plan.live, true));
    }

    template<class Factory>
    void measure(benchmark::State& state, Factory make, bool invalid = false) {
        const auto size = uint32_t(state.range(0));
        auto w = make(size);
        auto sample = w.compile();
        if (bool(sample) == invalid || (invalid && !sample.error.starts_with("cycle"))) {
            state.SkipWithError(invalid ? "Expected cycle" : sample.error.c_str());
            return;
        }
        report(state, sample);
        for (auto _ : state) {
            auto plan = w.compile();
            benchmark::DoNotOptimize(plan);
        }
    }

    void BM_RenderGraphFanOut(benchmark::State& s) { measure(s, fanOut); }
    void BM_RenderGraphDeepChain(benchmark::State& s) { measure(s, chain); }
    void BM_RenderGraphSparseUpdates(benchmark::State& s) { measure(s, sparse); }
    void BM_RenderGraphDead(benchmark::State& s) { measure(s, dead); }
    void BM_RenderGraphLookahead(benchmark::State& s) { measure(s, lookahead); }
    void BM_RenderGraphScopeMerging(benchmark::State& s) { measure(s, composites); }
    void BM_RenderGraphMixedReaders(benchmark::State& s) { measure(s, mixed); }

    void BM_RenderGraphRandomDAG(benchmark::State& s) {
        const bool invalid = s.range(1) != 0;
        measure(s, [invalid](uint32_t n) { return randomDag(n, 137, invalid); }, invalid);
    }

    void BM_RenderGraphBuild(benchmark::State& s) {
        const auto count = uint32_t(s.range(0));
        for (auto _ : s) {
            auto w = randomDag(count, 137);
            benchmark::DoNotOptimize(w);
        }
    }

    void BM_RenderGraphHistoryPingPong(benchmark::State& s) {
        constexpr uint32_t frames = 10000;
        for (auto _ : s) {
            History history;
            for (uint32_t i = 0; i < frames; ++i) {
                auto p = history.advance();
                if (!p) {
                    s.SkipWithError(p.error.c_str());
                    return;
                }
                benchmark::DoNotOptimize(p);
            }
        }
        s.SetItemsProcessed(s.iterations() * frames);
    }

    void sizes(benchmark::Benchmark* b) {
        for (int n : {10, 100, 1000, 2500, 5000, 10000}) b->Arg(n);
        b->UseRealTime()->Unit(benchmark::kMicrosecond);
    }
    BENCHMARK(BM_RenderGraphFanOut)->Arg(1)->Apply(sizes);
    BENCHMARK(BM_RenderGraphDeepChain)->Apply(sizes);
    BENCHMARK(BM_RenderGraphSparseUpdates)->ArgName("changed")->Arg(0)->Arg(1)->Arg(32)->Arg(1024)
        ->Arg(32768)->UseRealTime()->Unit(benchmark::kMicrosecond);
    BENCHMARK(BM_RenderGraphDead)->Apply(sizes);
    BENCHMARK(BM_RenderGraphLookahead)->Apply(sizes);
    BENCHMARK(BM_RenderGraphScopeMerging)->RangeMultiplier(10)->Range(1, 1000)->UseRealTime();
    BENCHMARK(BM_RenderGraphMixedReaders)->Apply(sizes);
    BENCHMARK(BM_RenderGraphRandomDAG)->ArgsProduct({{32, 256, 2048}, {0, 1}})
        ->ArgNames({"nodes", "cycle"})->UseRealTime();
    BENCHMARK(BM_RenderGraphBuild)->Apply(sizes);
    BENCHMARK(BM_RenderGraphHistoryPingPong)->UseRealTime()->Unit(benchmark::kMillisecond);
}
