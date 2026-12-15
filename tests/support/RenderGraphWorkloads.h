#pragma once

#include <Engine/Graphics/RenderGraph.h>
#include <algorithm>
#include <random>

namespace Zero::RG::Stress
{
    constexpr Command compute{.op = Op::Dispatch, .pipeline = {1}};
    constexpr State uploaded{bit(Access::TransferDst), bit(Stage::Fixed)};

    struct Workload {
        Graph graph;
        std::vector<State> initial;
        Plan compile() const { return graph.compile(1920, 1080, initial); }
    };

    inline Workload fanOut(uint32_t readers) {
        Workload w;
        auto& g = w.graph;
        auto fill = g.add("Produce", {.op = Op::FillBuffer});
        auto b = g.write(fill, g.buffer("Shared", {.bytes = 64}), Access::TransferDst, Load::Discard);
        for (uint32_t i = 0; i < readers; ++i)
            g.read(g.add("Consumer", compute, true), b, Access::StorageRead, Stage::Compute);
        return w;
    }

    inline Workload chain(uint32_t passes) {
        Workload w;
        auto& g = w.graph;
        auto b = g.importBuffer({1});
        for (uint32_t i = 0; i < passes; ++i)
            b = g.write(g.add("Update", compute), b, Access::StorageReadWrite, Load::Preserve, Stage::Compute);
        g.exportBuffer(b);
        return w;
    }

    inline Workload sparse(uint32_t changed) {
        Workload w;
        auto& g = w.graph;
        constexpr uint32_t count = 32768;
        auto draw = g.add("Resident", compute, true);
        for (uint32_t i = 0; i < count; ++i)
            g.read(draw, g.importBuffer({i + 1}), Access::StorageRead, Stage::Compute);
        // Use the compiler's steady state, then scatter uploads across the working set.
        w.initial.assign(count, uploaded);
        w.initial = w.compile().finalStates;
        for (uint32_t i = 0; i < changed; ++i)
            w.initial[(i * 7919) % count] = uploaded;
        return w;
    }

    inline Workload dead(uint32_t passes) {
        Workload w;
        auto& g = w.graph;
        for (uint32_t i = 0; i < passes; ++i) {
            auto pass = g.add("Optional", compute, i % 100 == 0);
            g.write(pass, g.image("Scratch", {}), Access::StorageWrite, Load::Discard, Stage::Compute);
        }
        return w;
    }

    inline Workload lookahead(uint32_t count) {
        Workload w;
        auto& g = w.graph;
        for (uint32_t i = 0; i < count; ++i)
            g.read(g.add("First", compute, true), g.importBuffer({i + 1}), Access::StorageRead, Stage::Compute);
        for (uint32_t i = 0; i < count; ++i)
            g.read(g.add("Later", compute, true), g.importBuffer({i + 1}), Access::Uniform, Stage::Compute);
        w.initial.assign(count, uploaded);
        return w;
    }

    inline Workload composites(uint32_t count) {
        Workload w;
        auto& g = w.graph;
        auto color = g.image("Color", {.source = Source::Swapchain, .format = Format::Surface});
        auto texture = g.importTexture({1});
        for (uint32_t i = 0; i < count; ++i) {
            auto p = g.add("Blend", {.op = Op::FullscreenTriangle, .pipeline = {1}});
            g.read(p, texture, Access::Sample, Stage::Fragment);
            color = g.write(p, color, Access::Color, i ? Load::Preserve : Load::Clear);
        }
        g.present(color);
        return w;
    }

    inline Workload mixed(uint32_t count) {
        Workload w;
        auto& g = w.graph;
        auto color = g.image("Color", {.source = Source::Swapchain, .format = Format::Surface});
        auto produce = g.add("Cull", compute);
        auto consume = g.add("Inspect", compute, true);
        auto draw = g.add("Indirect draw", {.op = Op::DrawList});
        for (uint32_t i = 0; i < count; ++i) {
            auto b = g.write(produce, g.buffer("Commands", {.bytes = 64}), Access::StorageWrite,
                             Load::Discard, Stage::Compute);
            g.read(consume, b, Access::StorageRead, Stage::Compute);
            g.read(draw, b, Access::StorageRead, Stage::Vertex);
            g.read(draw, b, Access::Uniform, Stage::Fragment);
            g.read(draw, b, Access::Indirect);
        }
        g.present(g.write(draw, color, Access::Color, Load::Clear));
        return w;
    }

    // Declare the nodes in shuffled order and assign versions in logical order.
    // The logical order is a valid schedule, but usually not the only one.
    inline Workload randomDag(uint32_t count, uint32_t seed, bool cycle = false) {
        Workload w;
        auto& g = w.graph;
        std::mt19937 rng(seed);
        std::vector<Pass> passes;
        for (uint32_t i = 0; i < count; ++i)
            passes.push_back(g.add("Node", compute, i == 0 || rng() % 5 == 0));
        std::shuffle(passes.begin(), passes.end(), rng);
        std::vector<Buffer> buffers;
        for (uint32_t i = 0; i < 2 + count / 5; ++i)
            buffers.push_back(g.importBuffer({i + 1}));
        for (uint32_t i = 0; i < count; ++i) {
            auto p = passes[i];
            auto dst = rng() % buffers.size();
            auto src = (dst + 1 + rng() % (buffers.size() - 1)) % buffers.size();
            g.read(p, buffers[src], rng() % 2 ? Access::StorageRead : Access::Uniform, Stage::Compute);
            if (rng() % 4) {
                bool preserve = rng() % 2;
                buffers[dst] = g.write(p, buffers[dst], preserve ? Access::StorageReadWrite : Access::StorageWrite,
                                       preserve ? Load::Preserve : Load::Discard, Stage::Compute);
            }
            if (i && rng() % 3 == 0) g.after(p, passes[rng() % i]);
        }
        if (cycle) {
            g.after(g.passAt(0), g.passAt(1));
            g.after(g.passAt(1), g.passAt(0));
        }
        return w;
    }

    struct History {
        std::array<State, 2> physical{};
        uint32_t frame = 0;

        Plan advance() {
            Graph g;
            const auto next = frame % 2;
            auto p = g.add("Temporal", compute);
            auto out = g.importTexture({1 + next}, Format::RGBA16F, {}, false);
            if (frame % 97 != 0)
                g.read(p, g.importTexture({2 - next}), Access::Sample, Stage::Compute);
            g.exportImage(g.write(p, out, Access::StorageWrite, Load::Discard, Stage::Compute));
            const State initial[] = {physical[next], physical[1 - next]};
            auto plan = g.compile(64, 64, {initial, g.resources().size()});
            if (plan) {
                physical[next] = plan.finalStates[0];
                if (plan.finalStates.size() == 2) physical[1 - next] = plan.finalStates[1];
                ++frame;
            }
            return plan;
        }
    };
}
