#include <Engine/Graphics/RenderGraph.h>
#include <benchmark/benchmark.h>

namespace
{
    using namespace Zero::RG;

    // Same geometry, same queue. Only the first frame uploads the vertex data.
    void BM_RenderGraphGeometry(benchmark::State& state)
    {
        const auto count = static_cast<uint32_t>(state.range(0));
        const bool repeat = state.range(1) != 0;
        Graph graph;
        auto draw = graph.add("Opaque", {.op = Op::DrawList});
        auto surface = graph.image("Surface", {.source = Source::Swapchain, .format = Format::Surface});
        graph.present(graph.write(draw, surface, Access::Color, Load::Clear));
        for (uint32_t i = 1; i <= count; ++i)
            graph.read(draw, graph.importBuffer({i}), Access::StorageRead, Stage::Vertex);

        std::vector<State> initial(graph.resources().size(), {bit(Access::TransferDst), bit(Stage::Fixed)});
        initial[surface.resource] = {};
        if (repeat) {
            initial = graph.compile(1920, 1080, initial).finalStates;
            initial[surface.resource] = {};
        }
        size_t barriers = 0;
        for (auto _ : state) {
            auto plan = graph.compile(1920, 1080, initial);
            if (!plan) {
                state.SkipWithError(plan.error.c_str());
                return;
            }
            barriers = plan.steps.front().barriers.size();
            benchmark::DoNotOptimize(plan.steps.data());
        }
        state.counters["initial_barriers"] = static_cast<double>(barriers);
    }

    BENCHMARK(BM_RenderGraphGeometry)
        ->ArgsProduct({{1000, 10000, 32768}, {0, 1}})
        ->ArgNames({"buffers", "repeat"})
        ->Unit(benchmark::kMicrosecond);

    void BM_RenderGraphHistory(benchmark::State& state)
    {
        Graph graph;
        auto history = graph.importTexture({1});
        auto next = graph.importTexture({2}, Format::RGBA16F, {}, false);
        auto pass = graph.add("History", {.op = Op::Dispatch, .pipeline = {1}});
        graph.read(pass, history, Access::Sample, Stage::Compute);
        graph.exportImage(graph.write(pass, next, Access::StorageWrite, Load::Discard, Stage::Compute));
        const State initial[] = {
            {bit(Access::StorageWrite), bit(Stage::Compute), Layout::General},
            {bit(Access::Sample), bit(Stage::Compute), Layout::General}
        };
        size_t transitions = 0;
        for (auto _ : state) {
            auto plan = graph.compile(1920, 1080, initial);
            if (!plan) {
                state.SkipWithError(plan.error.c_str());
                return;
            }
            transitions = 0;
            for (const auto& barrier : plan.steps.front().barriers)
                transitions += barrier.before.layout != barrier.after.layout;
            benchmark::DoNotOptimize(plan.steps.data());
        }
        state.counters["layout_changes"] = static_cast<double>(transitions);
    }
    BENCHMARK(BM_RenderGraphHistory);
}
