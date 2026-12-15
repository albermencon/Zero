#include <doctest.h>
#include "support/RenderGraphWorkloads.h"

namespace
{
    using namespace Zero::RG;
    using namespace Zero::RG::Stress;

    // Independent, intentionally slow reference. Compare every pair of uses
    // instead of relying on the compiler's version tables or dependency edges.
    std::vector<uint32_t> referenceOrder(const Graph& g) {
        const auto& nodes = g.nodes();
        const auto n = nodes.size();
        enum { Order = 1, Keep = 2 };
        std::vector<std::vector<int>> deps(n, std::vector<int>(n));
        std::vector<bool> live(n);
        for (size_t i = 0; i < n; ++i) {
            live[i] = nodes[i].sideEffect;
            for (auto prev : nodes[i].after) deps[i][prev.index] = Keep;
            for (size_t j = 0; j < n; ++j) if (i != j) {
                for (auto& a : nodes[i].uses) for (auto& b : nodes[j].uses) {
                    if (a.value.resource != b.value.resource) continue;
                    if (b.write && b.value.number + 1 == a.value.number &&
                        (!a.write || a.load == Load::Preserve))
                        deps[i][j] = Keep;
                    // Finish using every surviving earlier version before this overwrite.
                    if (a.write && b.value.number + unsigned(b.write) <= a.value.number)
                        deps[i][j] |= Order;
                }
            }
        }
        bool changed;
        do {
            changed = false;
            for (size_t i = 0; i < n; ++i) if (live[i])
                for (size_t j = 0; j < n; ++j)
                    if ((deps[i][j] & Keep) && !live[j]) live[j] = changed = true;
        } while (changed);
        std::vector<uint32_t> order;
        while (std::ranges::count(live, true)) {
            uint32_t i = 0;
            for (; i < n; ++i) if (live[i]) {
                size_t j = 0;
                while (j < n && !(live[j] && deps[i][j])) ++j;
                if (j == n) break;
            }
            if (i == n) return {}; // cycle
            order.push_back(i);
            live[i] = false;
        }
        return order;
    }

    bool coversHazards(const Graph& g, const Plan& plan, const std::vector<uint32_t>& order) {
        if (order.size() != plan.steps.size()) return false;
        struct Seen { uint32_t writer = 0, readers = 0, visible = 0; };
        std::vector<Seen> seen(g.resources().size());
        for (size_t i = 0; i < order.size(); ++i) {
            auto& step = plan.steps[i];
            if (step.passes.size() != 1 || step.passes.front() != order[i]) return false;
            for (auto& u : g.nodes()[order[i]].uses) {
                auto& s = seen[u.value.resource];
                auto src = s.writer | (u.write ? s.readers : 0);
                auto dst = bit(u.access);
                if (src && (u.write || !(s.visible & dst))) {
                    auto it = std::ranges::find(step.barriers, u.value.resource, &Barrier::resource);
                    if (it == step.barriers.end() || (it->before.accesses & src) != src ||
                        !(it->after.accesses & dst) || !(it->before.stages & bit(Stage::Compute)) ||
                        !(it->after.stages & bit(Stage::Compute))) return false;
                    s.visible |= it->after.accesses;
                }
                if (u.write) s = {dst};
                else s.readers |= dst;
            }
        }
        return true;
    }

    TEST_CASE("RenderGraph stress - seeded DAGs agree with all-pairs schedule and hazards") {
        for (uint32_t seed = 0; seed < 2048; ++seed) {
            CAPTURE(seed);
            auto w = randomDag(2 + seed % 31, seed, seed % 5 == 0);
            auto order = referenceOrder(w.graph);
            auto p = w.compile();
            REQUIRE(bool(p) == !order.empty());
            if (!p) {
                CHECK(p.error.starts_with("cycle"));
                continue;
            }
            CHECK(coversHazards(w.graph, p, order));
            CHECK(std::ranges::count(p.live, true) == order.size());
            CHECK(w.graph.dump(p) == w.graph.dump(w.compile()));
        }
    }

    TEST_CASE("RenderGraph stress - sparse uploads only invalidate changed residents") {
        for (auto changed : {0u, 1u, 32u, 1024u, 32768u}) {
            CAPTURE(changed);
            auto w = sparse(changed);
            auto p = w.compile();
            REQUIRE(bool(p));
            REQUIRE(p.steps.size() == 1);
            REQUIRE(p.steps[0].barriers.size() == changed);
            for (auto& b : p.steps[0].barriers) {
                CHECK(w.initial[b.resource].visibleReads == 0);
                CHECK(b.before.accesses == bit(Access::TransferDst));
            }
        }
    }

    TEST_CASE("RenderGraph stress - shared producers, deep chains and dead branches") {
        constexpr uint32_t n = 10000;
        auto wide = fanOut(n).compile();
        REQUIRE(bool(wide));
        REQUIRE(wide.steps.size() == n + 1);
        CHECK(wide.edges.size() == n);
        for (size_t i = 0; i <= n; ++i)
            CHECK(wide.steps[i].barriers.size() == (i == 1 ? 1u : 0u));
        auto deep = chain(n).compile();
        REQUIRE(bool(deep));
        REQUIRE(deep.steps.size() == n + 1);
        for (uint32_t i = 0; i < n; ++i) {
            CHECK(deep.steps[i].passes.front() == i);
            CHECK(deep.steps[i].barriers.size() == (i ? 1u : 0u));
        }
        auto culled = dead(n).compile();
        REQUIRE(bool(culled));
        CHECK(culled.steps.size() == n / 100);
        for (uint32_t i = 0; i < n; ++i)
            CHECK((culled.lifetimes[i].first != Invalid) == (i % 100 == 0));
    }

    TEST_CASE("RenderGraph stress - barrier destinations include distant and mixed readers") {
        constexpr uint32_t n = 1024;
        auto p = lookahead(n).compile();
        REQUIRE(bool(p));
        REQUIRE(p.steps.size() == 2 * n);
        for (uint32_t i = 0; i < n; ++i) {
            REQUIRE(p.steps[i].barriers.size() == 1);
            CHECK(p.steps[i].barriers[0].after.accesses == (bit(Access::StorageRead) | bit(Access::Uniform)));
            CHECK(p.steps[i + n].barriers.empty());
        }
        auto m = mixed(n).compile();
        REQUIRE(bool(m));
        REQUIRE(m.steps.size() == 4);
        REQUIRE(m.steps[1].barriers.size() == n);
        CHECK(m.steps[2].barriers.size() == 1);
        for (auto& b : m.steps[1].barriers) {
            CHECK(b.after.stages == (bit(Stage::Compute) | bit(Stage::Vertex) | bit(Stage::Fragment) | bit(Stage::Fixed)));
            CHECK(b.after.accesses == (bit(Access::StorageRead) | bit(Access::Uniform) | bit(Access::Indirect)));
        }
    }

    TEST_CASE("RenderGraph stress - visibility expires when an image leaves its layout") {
        Graph g;
        auto image = g.importTexture({1});
        auto first = g.add("Read", compute, true);
        g.read(first, image, Access::Sample, Stage::Compute);
        auto copy = g.add("Readback", {.op = Op::Copy}, true);
        g.read(copy, image, Access::TransferSrc);
        g.after(copy, first);
        auto draw = g.add("Blend", {.op = Op::DrawList}, true);
        g.after(draw, copy);
        g.read(draw, image, Access::Sample, Stage::Fragment);
        g.write(draw, g.image("Color", {}), Access::Color, Load::Clear);
        State initial[] = {{bit(Access::StorageWrite), bit(Stage::Compute), Layout::General}, {}};
        SUBCASE("previous graph writer") {}
        SUBCASE("externally initialized image") {
            initial[0] = {.layout = Layout::TransferSrc};
        }
        auto p = g.compile(32, 32, initial);
        REQUIRE(bool(p));
        REQUIRE(p.steps.size() == 3);
        for (auto& step : p.steps) REQUIRE_FALSE(step.barriers.empty());
        CHECK(p.steps[0].barriers.front().after.stages == bit(Stage::Compute));
        CHECK(p.steps[1].barriers.front().after.layout == Layout::TransferSrc);
        CHECK(p.steps[2].barriers.front().after.stages == bit(Stage::Fragment));
        Graph next;
        next.read(next.add("Resume", compute, true), next.importTexture({1}), Access::Sample, Stage::Compute);
        auto resumed = next.compile(32, 32, {p.finalStates.data(), 1});
        REQUIRE(bool(resumed));
        REQUIRE(resumed.steps[0].barriers.size() == 1);
        CHECK((resumed.steps[0].barriers[0].before.stages & bit(Stage::Fragment)) != 0);
        CHECK(resumed.steps[0].barriers[0].after.stages == bit(Stage::Compute));
        auto repeat = next.compile(32, 32, resumed.finalStates);
        REQUIRE(bool(repeat));
        CHECK(repeat.steps[0].barriers.empty());
    }

    TEST_CASE("RenderGraph stress - scope merging and randomized attachment loads") {
        auto p = composites(1000).compile();
        REQUIRE(bool(p));
        REQUIRE(p.steps.size() == 2);
        CHECK(p.steps[0].passes.size() == 1000);
        CHECK(p.steps[0].color.load == Load::Clear);
        CHECK(p.steps[0].color.store);
        std::mt19937 rng(217);
        Graph g;
        auto c = g.image("Output", {.source = Source::Swapchain, .format = Format::Surface});
        std::vector<Load> loads;
        for (int i = 0; i < 1000; ++i) {
            auto load = i == 0 ? Load::Clear : Load(rng() % 3);
            if (load != Load::Preserve) loads.push_back(load);
            c = g.write(g.add("Layer", {.op = Op::DrawList}, true), c, Access::Color, load);
        }
        g.present(c);
        auto plan = g.compile(64, 64);
        REQUIRE(bool(plan));
        REQUIRE(plan.steps.size() == loads.size() + 1);
        for (size_t i = 0; i < loads.size(); ++i) {
            CHECK(plan.steps[i].color.load == loads[i]);
            CHECK(plan.steps[i].color.store == (i == loads.size() - 1));
        }
    }

    TEST_CASE("RenderGraph stress - 10000 history frames with intermittent resets") {
        History h;
        for (uint32_t i = 0; i < 10000; ++i) {
            auto p = h.advance();
            REQUIRE(bool(p));
            CHECK(p.finalStates.size() == (i % 97 ? 2 : 1));
            CHECK(p.finalStates[0].layout == Layout::General);
            REQUIRE(p.steps.front().barriers.size() == p.finalStates.size());
            for (auto& b : p.steps.front().barriers) {
                CHECK(b.after.layout == Layout::General);
                if (i >= 2) CHECK(b.before.layout == Layout::General);
                if (b.resource == 0 && i >= 2 && (i - 1) % 97)
                    CHECK((b.before.accesses & bit(Access::Sample)) != 0);
            }
        }
    }
}
