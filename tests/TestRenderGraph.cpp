#include <doctest.h>
#include <Engine/Graphics/FrameData.h>
#include <algorithm>
#include <cstring>
#include <string>

using namespace Zero::RG;

TEST_CASE("RenderGraph - imported storage history keeps its descriptor layout when only sampled") {
    Graph g;
    auto history = g.importTexture({1});
    auto sample = g.add("Read history", {.op = Op::Dispatch, .pipeline = {1}}, true);
    g.read(sample, history, Access::Sample, Stage::Compute);
    State previous{bit(Access::StorageWrite), bit(Stage::Compute), Layout::General};
    auto plan = g.compile(64, 64, {&previous, 1});
    REQUIRE_MESSAGE(bool(plan), plan.error);
    REQUIRE(plan.steps.front().barriers.size() == 1);
    const auto& barrier = plan.steps.front().barriers.front();
    CHECK(barrier.before.layout == Layout::General);
    CHECK(barrier.after.layout == Layout::General);
    CHECK(barrier.after.accesses == bit(Access::Sample));
    CHECK(plan.finalStates.front().layout == Layout::General);

    previous = {bit(Access::TransferDst), bit(Stage::Fixed), Layout::Sampled};
    auto ordinary = g.compile(64, 64, {&previous, 1});
    REQUIRE(bool(ordinary));
    CHECK(ordinary.finalStates.front().layout == Layout::Sampled);

    previous = {.accesses = bit(Access::Color), .stages = bit(Stage::Fixed), .layout = Layout::Color, .sampleInGeneral = true};
    auto attachment = g.compile(64, 64, {&previous, 1});
    REQUIRE(bool(attachment));
    CHECK(attachment.finalStates.front().layout == Layout::General);
}

TEST_CASE("RenderGraph - repeated reads preserve visibility and all prior readers") {
    Graph g;
    auto input = g.importBuffer({1});
    auto read = g.add("Read", {.op = Op::Dispatch, .pipeline = {1}}, true);
    g.read(read, input, Access::StorageRead, Stage::Compute);
    State prior{};
    SUBCASE("immutable import") {}
    SUBCASE("uploaded once") { prior = {bit(Access::TransferDst), bit(Stage::Fixed)}; }
    auto first = g.compile(1, 1, {&prior, 1});
    REQUIRE(bool(first));
    CHECK(first.steps.front().barriers.size() == (prior.accesses ? 1u : 0u));
    auto second = g.compile(1, 1, first.finalStates);
    REQUIRE(bool(second));
    CHECK(second.steps.front().barriers.empty());

    Graph graphics;
    auto buffer = graphics.importBuffer({1});
    auto surface = graphics.image("Color", {.source = Source::Swapchain, .format = Format::Surface});
    auto draw = graphics.add("Vertex read", {.op = Op::DrawList});
    graphics.read(draw, buffer, Access::StorageRead, Stage::Vertex);
    graphics.present(graphics.write(draw, surface, Access::Color, Load::Clear));
    State incoming[] = {second.finalStates.front(), {}};
    auto third = graphics.compile(1, 1, incoming);
    REQUIRE(bool(third));
    CHECK(third.steps.front().barriers.size() == (prior.accesses ? 2u : 1u));

    Graph overwrite;
    auto fill = overwrite.add("Overwrite", {.op = Op::FillBuffer}, true);
    overwrite.write(fill, overwrite.importBuffer({1}), Access::TransferDst, Load::Discard);
    auto fourth = overwrite.compile(1, 1, {third.finalStates.data(), 1});
    REQUIRE(bool(fourth));
    REQUIRE(fourth.steps.front().barriers.size() == 1);
    const auto stages = fourth.steps.front().barriers.front().before.stages;
    CHECK((stages & bit(Stage::Compute)) != 0);
    CHECK((stages & bit(Stage::Vertex)) != 0);
}

TEST_CASE("RenderGraph - reject malformed capture before recording") {
    Graph g;
    auto target = g.image("Surface", {.source = Source::Swapchain, .format = Format::Surface});
    auto draw = g.add("Opaque", {.op = Op::DrawList});
    target = g.write(draw, target, Access::Color, Load::Clear);
    auto capture = g.add("Capture", {.op = Op::Capture});
    SUBCASE("missing source") {}
    SUBCASE("buffer source") { g.read(capture, g.importBuffer({1}), Access::TransferSrc); }
    SUBCASE("wrong image") { g.read(capture, g.importTexture({1}), Access::TransferSrc); }
    SUBCASE("extra use") {
        g.read(capture, target, Access::TransferSrc);
        g.read(capture, g.importBuffer({1}), Access::TransferSrc);
    }
    SUBCASE("duplicate capture") {
        g.read(capture, target, Access::TransferSrc);
        auto duplicate = g.add("Capture again", {.op = Op::Capture});
        g.read(duplicate, target, Access::TransferSrc);
    }
    SUBCASE("stale color") {
        g.read(capture, target, Access::TransferSrc);
        auto blend = g.add("Blend", {.op = Op::DrawList});
        target = g.write(blend, target, Access::Color, Load::Preserve);
    }
    g.present(target);
    auto plan = g.compile(64, 64);
    CHECK_FALSE(bool(plan));
    CHECK(plan.error.find("Capture") != std::string::npos);
}

TEST_CASE("RenderGraph - sort keys preserve Sky pass and ordering") {
    using namespace Zero::RHI;
    const RenderPass passes[] = {
        RenderPass::DepthPrepass, RenderPass::Opaque, RenderPass::Sky,
        RenderPass::Transparent, RenderPass::UI
    };
    DrawSortKey prev = 0;
    bool hasPrev = false;
    for (auto pass : passes) {
        const uint16_t pipeId = 0x123u;
        const DrawSortKey key = CreateSortKey(pass, 1u, pipeId, 7u, 0.25f);
        CHECK(GetRenderPassFromSortKey(key) == pass);
        CHECK(GetPipelineIdFromSortKey(key) == pipeId);
        if (hasPrev) CHECK(prev < key);
        prev = key;
        hasPrev = true;
    }
    // Transparent sorts back-to-front (farther depth has smaller key)
    const DrawSortKey nearKey = CreateSortKey(RenderPass::Transparent, 0u, 1u, 0u, 0.2f);
    const DrawSortKey farKey  = CreateSortKey(RenderPass::Transparent, 0u, 1u, 0u, 0.8f);
    CHECK(farKey < nearKey);
    // Sky uses opaque-style ascending depth encoding
    const DrawSortKey skyNear = CreateSortKey(RenderPass::Sky, 0u, 1u, 0u, 0.2f);
    const DrawSortKey skyFar  = CreateSortKey(RenderPass::Sky, 0u, 1u, 0u, 0.8f);
    CHECK(skyNear < skyFar);
}

TEST_CASE("RenderGraph - clear, split, cull and compose independent depth effects") {
    Zero::FrameData frame;
    auto& g = frame.graph;
    auto scene = frame.BeginSceneGraph();
    auto color = scene.color;
    unsigned effects = 0;
    SUBCASE("baseline") {}
    SUBCASE("two effects") { effects = 2; }
    for (unsigned i = 0; i < effects + 1; ++i) {
        auto mask = g.image("Mask", {.extent = {.divisor = 2}});
        auto ray = g.add("Read depth", {.op = Op::Dispatch, .pipeline = {1}, .constantSize = 4});
        g.read(ray, scene.depth, Access::Sample, Stage::Compute);
        mask = g.write(ray, mask, Access::StorageWrite, Load::Discard, Stage::Compute);
        g.patch(ray, mask, Binding::StorageIndex, 0, Stage::Compute);
        g.dispatchCovering(ray, mask, {8, 8, 1});
        if (i == effects) continue;
        auto blend = g.add("Blend", {.op = Op::FullscreenTriangle, .pipeline = {1}});
        g.read(blend, mask, Access::Sample, Stage::Fragment);
        g.read(blend, scene.depth, Access::DepthRead);
        color = g.write(blend, color, Access::Color, Load::Preserve);
    }
    auto ui = g.add("UI", {.op = Op::NativeUI});
    color = g.write(ui, color, Access::Color, Load::Preserve);
    g.read(ui, scene.depth, Access::DepthRead);
    g.present(color);
    auto plan = g.compile(101, 65);
    REQUIRE_MESSAGE(bool(plan), plan.error);
    CHECK(plan.lifetimes.back().first == Invalid);
    CHECK(std::ranges::count_if(plan.steps, [](auto& s) { return s.rendering; }) == (effects ? 2 : 1));
    CHECK(plan.steps.front().depth.store == bool(effects));
    CHECK(plan.steps.front().color.store);
    CHECK(plan.steps.front().color.load == Load::Clear);
    CHECK(g.dump(plan).find("culled Read depth") != std::string::npos);
    if (effects) {
        CHECK(plan.lifetimes[2].width == 51);
        CHECK(plan.lifetimes[2].height == 33);
        auto& suffix = plan.steps[plan.steps.size() - 2];
        CHECK(suffix.depth.readOnly);
        CHECK(suffix.color.load == Load::Preserve);
        CHECK(suffix.passes.size() == 3);
    }
}

TEST_CASE("RenderGraph - fragment-only depth sampling splits without empty dispatch and hoists across B") {
    Zero::FrameData frame;
    auto& g = frame.graph;
    auto scene = frame.BeginSceneGraph();
    auto color = scene.color;

    SUBCASE("fragment-only soft particles") {
        auto soft = g.add("Soft particles", {.op = Op::FullscreenTriangle, .pipeline = {2}});
        g.read(soft, scene.depth, Access::Sample, Stage::Fragment);
        g.read(soft, scene.depth, Access::DepthRead);
        color = g.write(soft, color, Access::Color, Load::Preserve);
        g.present(color);

        auto plan = g.compile(128, 64);
        REQUIRE_MESSAGE(bool(plan), plan.error);
        CHECK(std::ranges::count_if(plan.steps, [](auto& s) { return s.rendering; }) == 2);
        CHECK(std::ranges::count_if(plan.steps, [&](auto& s) {
            return !s.rendering && !s.passes.empty() && g.nodes()[s.passes[0]].command.op == Op::Dispatch;
        }) == 0);
        CHECK(plan.steps[0].depth.store);
        CHECK(plan.steps[1].depth.readOnly);
        bool sawDepthTransition = false;
        for (const auto& b : plan.steps[1].barriers) {
            if (b.resource == scene.depth.resource) {
                sawDepthTransition = true;
                CHECK(b.before.layout == Layout::Depth);
                CHECK(b.after.layout == Layout::DepthReadOnly);
                CHECK((b.after.stages & bit(Stage::Fragment)) != 0);
                CHECK((b.after.accesses & bit(Access::Sample)) != 0);
                CHECK((b.after.accesses & bit(Access::DepthRead)) != 0);
            }
        }
        CHECK(sawDepthTransition);
    }

    SUBCASE("cloud compute + cloud blend + fragment depth-sampling soft particles share one B scope") {
        auto clouds = g.image("Clouds", {.extent = {.divisor = 2}});
        auto ray = g.add("Cloud raymarch", {.op = Op::Dispatch, .pipeline = {1}});
        g.read(ray, scene.depth, Access::Sample, Stage::Compute);
        clouds = g.write(ray, clouds, Access::StorageWrite, Load::Discard, Stage::Compute);
        g.dispatchCovering(ray, clouds, {8, 8, 1});

        auto blend = g.add("Cloud blend", {.op = Op::FullscreenTriangle, .pipeline = {2}});
        g.read(blend, clouds, Access::Sample, Stage::Fragment);
        g.read(blend, scene.depth, Access::DepthRead);
        color = g.write(blend, color, Access::Color, Load::Preserve);

        auto soft = g.add("Soft particles", {.op = Op::FullscreenTriangle, .pipeline = {3}});
        g.read(soft, scene.depth, Access::Sample, Stage::Fragment);
        g.read(soft, scene.depth, Access::DepthRead);
        color = g.write(soft, color, Access::Color, Load::Preserve);
        g.present(color);

        auto plan = g.compile(128, 64);
        REQUIRE_MESSAGE(bool(plan), plan.error);
        // Scope A (opaque) -> Cloud compute -> Scope B (cloud blend + soft particles merged) -> Present
        CHECK(std::ranges::count_if(plan.steps, [](auto& s) { return s.rendering; }) == 2);
        auto& scopeB = plan.steps[plan.steps.size() - 2];
        CHECK(scopeB.rendering);
        CHECK(scopeB.depth.readOnly);
        CHECK(scopeB.passes.size() == 2);
        CHECK(scopeB.passes[0] == blend.index);
        CHECK(scopeB.passes[1] == soft.index);
        // The single Depth -> DepthReadOnly transition barrier coalesces Compute, Fragment, and DepthRead.
        int depthTransitions = 0;
        bool sawAllDepthConsumers = false;
        for (const auto& s : plan.steps) {
            for (const auto& b : s.barriers) {
                if (b.resource == scene.depth.resource && b.after.layout == Layout::DepthReadOnly) {
                    ++depthTransitions;
                    if ((b.after.stages & bit(Stage::Compute)) &&
                        (b.after.stages & bit(Stage::Fragment)) &&
                        (b.after.accesses & bit(Access::DepthRead)))
                        sawAllDepthConsumers = true;
                }
            }
        }
        CHECK(depthTransitions == 1);
        CHECK(sawAllDepthConsumers);
    }
}

TEST_CASE("RenderGraph - default frame after split frame synchronizes prior depth readers") {
    // Frame 1: split frame with compute and fragment depth sampling
    Graph split;
    auto c1 = split.image("Backbuffer", {.source = Source::Swapchain, .format = Format::Surface});
    auto d1 = split.image("Scene depth", {.source = Source::SceneDepth, .format = Format::Depth32});
    auto op1 = split.add("Opaque", {.op = Op::DrawList});
    c1 = split.write(op1, c1, Access::Color, Load::Clear);
    d1 = split.write(op1, d1, Access::DepthWrite, Load::Clear);
    auto comp = split.add("Depth compute", {.op = Op::Dispatch, .pipeline = {1}});
    split.read(comp, d1, Access::Sample, Stage::Compute);
    auto tmp = split.write(comp, split.image("Tmp", {}), Access::StorageWrite, Load::Discard, Stage::Compute);
    auto post = split.add("Post", {.op = Op::FullscreenTriangle, .pipeline = {2}});
    split.read(post, tmp, Access::Sample, Stage::Fragment);
    split.read(post, d1, Access::Sample, Stage::Fragment);
    split.read(post, d1, Access::DepthRead);
    c1 = split.write(post, c1, Access::Color, Load::Preserve);
    split.present(c1);
    auto splitPlan = split.compile(64, 64);
    REQUIRE_MESSAGE(bool(splitPlan), splitPlan.error);

    // Frame 2: default unsplit frame receiving Frame 1's final depth state (layout Undefined for clear)
    Graph def;
    auto c2 = def.image("Backbuffer", {.source = Source::Swapchain, .format = Format::Surface});
    auto d2 = def.image("Scene depth", {.source = Source::SceneDepth, .format = Format::Depth32});
    auto op2 = def.add("Opaque", {.op = Op::DrawList});
    c2 = def.write(op2, c2, Access::Color, Load::Clear);
    d2 = def.write(op2, d2, Access::DepthWrite, Load::Clear);
    def.present(c2);

    std::vector<State> initial(def.resources().size());
    initial[d2.resource] = splitPlan.finalStates[d1.resource];
    initial[d2.resource].layout = Layout::Undefined;
    auto defPlan = def.compile(64, 64, initial);
    REQUIRE_MESSAGE(bool(defPlan), defPlan.error);
    CHECK(std::ranges::count_if(defPlan.steps, [](auto& s) { return s.rendering; }) == 1);
    CHECK_FALSE(defPlan.steps[0].depth.store);

    bool foundDepthBarrier = false;
    for (const auto& b : defPlan.steps[0].barriers) {
        if (b.resource == d2.resource) {
            foundDepthBarrier = true;
            CHECK(b.before.layout == Layout::Undefined);
            CHECK(b.after.layout == Layout::Depth);
            CHECK((b.before.stages & bit(Stage::Compute)) != 0);
            CHECK((b.before.stages & bit(Stage::Fragment)) != 0);
            CHECK((b.before.accesses & bit(Access::DepthWrite)) != 0);
            CHECK((b.before.accesses & bit(Access::DepthRead)) != 0);
        }
    }
    CHECK(foundDepthBarrier);
}

TEST_CASE("RenderGraph - UI-only frame, capture ordering, diamond dependencies and multi-view") {
    SUBCASE("UI-only with capture before present") {
        Graph g;
        auto color = g.image("Backbuffer", {.source = Source::Swapchain, .format = Format::Surface});
        auto ui = g.add("Native UI", {.op = Op::NativeUI});
        color = g.write(ui, color, Access::Color, Load::Clear);
        auto cap = g.add("Capture", {.op = Op::Capture});
        g.read(cap, color, Access::TransferSrc);
        g.present(color);

        auto plan = g.compile(64, 64);
        REQUIRE_MESSAGE(bool(plan), plan.error);
        REQUIRE(plan.steps.size() == 3);
        CHECK(plan.steps[0].rendering);
        CHECK(plan.steps[0].color.load == Load::Clear);
        CHECK(plan.steps[0].color.store);
        CHECK(plan.steps[1].passes[0] == cap.index);
        CHECK(g.nodes()[plan.steps[2].passes[0]].command.op == Op::Present);
        // TransferSrc -> Present transition on final step
        REQUIRE(plan.steps[2].barriers.size() == 1);
        CHECK(plan.steps[2].barriers[0].before.layout == Layout::TransferSrc);
        CHECK(plan.steps[2].barriers[0].after.layout == Layout::Present);
    }

    SUBCASE("diamond dependency and export keep both branches live") {
        Graph g;
        auto src = g.buffer("Src", {.bytes = 64});
        auto a = g.add("Produce", {.op = Op::FillBuffer});
        src = g.write(a, src, Access::TransferDst, Load::Discard);

        auto bOut = g.buffer("Left", {.bytes = 64});
        auto b = g.add("Left branch", {.op = Op::Dispatch, .pipeline = {1}});
        g.read(b, src, Access::StorageRead, Stage::Compute);
        bOut = g.write(b, bOut, Access::StorageWrite, Load::Discard, Stage::Compute);

        auto cOut = g.buffer("Right", {.bytes = 64});
        auto c = g.add("Right branch", {.op = Op::Dispatch, .pipeline = {1}});
        g.read(c, src, Access::StorageRead, Stage::Compute);
        cOut = g.write(c, cOut, Access::StorageWrite, Load::Discard, Stage::Compute);

        auto dOut = g.buffer("Join", {.bytes = 64});
        auto d = g.add("Join", {.op = Op::Dispatch, .pipeline = {2}});
        g.read(d, bOut, Access::StorageRead, Stage::Compute);
        g.read(d, cOut, Access::StorageRead, Stage::Compute);
        dOut = g.write(d, dOut, Access::StorageWrite, Load::Discard, Stage::Compute);
        g.exportBuffer(dOut);

        auto plan = g.compile(16, 16);
        REQUIRE_MESSAGE(bool(plan), plan.error);
        CHECK(plan.live[a.index]);
        CHECK(plan.live[b.index]);
        CHECK(plan.live[c.index]);
        CHECK(plan.live[d.index]);
        // Export does not introduce a synthetic barrier on Join output
        CHECK(plan.steps.back().barriers.empty());
        CHECK((plan.finalStates[dOut.resource].accesses & bit(Access::StorageWrite)) != 0);
    }

    SUBCASE("multiple views with independent depth targets") {
        Graph g;
        auto cA = g.image("ViewA color", {.format = Format::RGBA16F, .extent = {64, 64, 1}});
        auto dA = g.image("ViewA depth", {.format = Format::Depth32, .extent = {64, 64, 1}});
        auto cB = g.image("ViewB color", {.source = Source::Swapchain, .format = Format::Surface});
        auto dB = g.image("ViewB depth", {.source = Source::SceneDepth, .format = Format::Depth32});

        auto viewA = g.add("ViewA", {.op = Op::DrawList});
        cA = g.write(viewA, cA, Access::Color, Load::Clear);
        dA = g.write(viewA, dA, Access::DepthWrite, Load::Clear);

        auto viewB = g.add("ViewB", {.op = Op::DrawList});
        g.read(viewB, cA, Access::Sample, Stage::Fragment);
        cB = g.write(viewB, cB, Access::Color, Load::Clear);
        dB = g.write(viewB, dB, Access::DepthWrite, Load::Clear);
        g.present(cB);

        auto plan = g.compile(128, 72);
        REQUIRE_MESSAGE(bool(plan), plan.error);
        CHECK(std::ranges::count_if(plan.steps, [](auto& s) { return s.rendering; }) == 2);
        CHECK(plan.steps[0].color.resource == cA.resource);
        CHECK(plan.steps[0].color.store);
        CHECK_FALSE(plan.steps[0].depth.store);
        CHECK(plan.steps[1].color.resource == cB.resource);
        CHECK(plan.steps[1].depth.resource == dB.resource);
        CHECK_FALSE(plan.steps[1].depth.store);
    }
}

TEST_CASE("RenderGraph - physical hazards do not retain discarded versions") {
    Graph g;
    auto b = g.importBuffer({123});
    CHECK(b == g.importBuffer({123}));
    auto dead = g.add("dead", {.op = Op::FillBuffer});
    auto v1 = g.write(dead, b, Access::TransferDst, Load::Discard);
    auto fill = g.add("fill", {.op = Op::FillBuffer});
    auto v2 = g.write(fill, v1, Access::TransferDst, Load::Discard);
    auto overwrite = g.add("overwrite", {.op = Op::FillBuffer}, true);
    g.write(overwrite, v2, Access::TransferDst, Load::Discard);
    for (auto stage : {Stage::Compute, Stage::Fragment}) {
        auto reader = g.add("reader", {.op = Op::Export});
        g.read(reader, v2, Access::StorageRead, stage);
    }
    auto p = g.compile(1, 1);
    REQUIRE_MESSAGE(bool(p), p.error);
    CHECK_FALSE(p.live[dead.index]);
    CHECK(p.steps.back().passes.front() == overwrite.index);
    REQUIRE(p.steps.back().barriers.size() == 1);
    CHECK((p.steps.back().barriers[0].before.stages & bit(Stage::Compute)) != 0);
    CHECK((p.steps.back().barriers[0].before.stages & bit(Stage::Fragment)) != 0);
}

TEST_CASE("RenderGraph - invalid graph diagnostics") {
    Graph g;
    auto b = g.buffer("scratch", {.bytes = 64});
    auto p = g.add("consumer", {.op = Op::Export});
    SUBCASE("undefined read") { g.read(p, b, Access::HostRead); }
    SUBCASE("partial write on uninitialized") { g.write(p, b, Access::StorageReadWrite, Load::Preserve, Stage::Compute); }
    SUBCASE("read-write discard") {
        auto init = g.importBuffer({7});
        g.write(g.add("rw", {.op = Op::Dispatch, .pipeline = {1}}, true), init, Access::StorageReadWrite, Load::Discard, Stage::Compute);
    }
    SUBCASE("stale handle") { g.clear(); g.read(g.add("new", {.op = Op::Export}), b, Access::HostRead); }
    SUBCASE("inconsistent repeated import") {
        g.importBuffer({55}, 64, true);
        g.importBuffer({55}, 128, true);
    }
    SUBCASE("two successors") { g.write(p, b, Access::TransferDst, Load::Discard); g.write(p, b, Access::TransferDst, Load::Discard); }
    SUBCASE("cycle diagnostics include names and reason") {
        auto q = g.add("producer", {.op = Op::FillBuffer});
        g.after(p, q);
        g.after(q, p);
        auto plan = g.compile(32, 32);
        CHECK_FALSE(bool(plan));
        CHECK(plan.error.find("cycle") != std::string::npos);
        CHECK(plan.error.find("consumer") != std::string::npos);
        CHECK(plan.error.find("producer") != std::string::npos);
        return;
    }
    SUBCASE("self dependency") { g.after(p, p); }
    SUBCASE("missing declaration for patch") { g.patch(p, b, Binding::Address, 0, Stage::Compute); }
    SUBCASE("overlapping patches") {
        auto init = g.importBuffer({9});
        auto c = g.add("comp", {.op = Op::Dispatch, .pipeline = {1}, .constantSize = 16}, true);
        g.read(c, init, Access::StorageRead, Stage::Compute);
        g.patch(c, init, Binding::Address, 0, Stage::Compute);
        g.patch(c, init, Binding::Address, 0, Stage::Compute);
    }
    SUBCASE("misaligned patch") {
        auto init = g.importBuffer({9});
        auto c = g.add("comp", {.op = Op::Dispatch, .pipeline = {1}, .constantSize = 16}, true);
        g.read(c, init, Access::StorageRead, Stage::Compute);
        g.patch(c, init, Binding::Address, 4, Stage::Compute);
    }
    SUBCASE("incompatible transient format") {
        g.image("bad", {.source = Source::Transient, .format = Format::Surface});
    }
    SUBCASE("sample swapchain forbidden") {
        auto sw = g.image("sw", {.source = Source::Swapchain, .format = Format::Surface});
        auto c = g.add("bad", {.op = Op::FullscreenTriangle, .pipeline = {1}}, true);
        g.read(c, sw, Access::Sample, Stage::Fragment);
    }
    SUBCASE("simultaneous depth write and depth sample forbidden") {
        auto d = g.image("depth", {.source = Source::SceneDepth, .format = Format::Depth32});
        auto a = g.add("A", {.op = Op::DrawList});
        d = g.write(a, d, Access::DepthWrite, Load::Clear);
        auto bad = g.add("Bad", {.op = Op::FullscreenTriangle, .pipeline = {1}}, true);
        g.read(bad, d, Access::Sample, Stage::Fragment);
        g.write(bad, d, Access::DepthWrite, Load::Preserve);
    }
    CHECK_FALSE(bool(g.compile(32, 32)));
}

TEST_CASE("RenderGraph - R32F Hi-Z mip chain frame 0 and frame 1+ WAR ordering") {
    constexpr uint32_t kMips = 5;
    auto buildHiZGraph = [&](Graph& g, bool prevValid, bool readUninitialized) {
        auto color = g.image("Color", {.source = Source::Swapchain, .format = Format::Surface});
        auto depth = g.image("Depth", {.source = Source::SceneDepth, .format = Format::Depth32});
        auto prepass = g.add("DepthPrepass", {.op = Op::DrawList});
        depth = g.write(prepass, depth, Access::DepthWrite, Load::Clear);

        auto cull = g.add("ChunkCull", {.op = Op::Dispatch, .pipeline = {1}, .constantSize = 8}, true);
        auto hiz = g.importTexture({7}, Format::R32F, {17, 9, 1}, prevValid);
        if (prevValid || readUninitialized) {
            g.read(cull, hiz, Access::Sample, Stage::Compute);
            g.patch(cull, hiz, Binding::SampledIndex, 0, Stage::Compute);
        }

        auto mip0 = g.add("HiZ mip 0", {.op = Op::Dispatch, .pipeline = {2}, .constantSize = 8});
        g.read(mip0, depth, Access::Sample, Stage::Compute);
        g.patch(mip0, depth, Binding::SampledIndex, 0, Stage::Compute);
        hiz = g.write(mip0, hiz, Access::StorageWrite, Load::Discard, Stage::Compute);

        for (uint32_t m = 1; m < kMips; ++m) {
            auto mipM = g.add("HiZ mip " + std::to_string(m), {.op = Op::Dispatch, .pipeline = {2}});
            hiz = g.write(mipM, hiz, Access::StorageReadWrite, Load::Preserve, Stage::Compute);
        }
        g.exportImage(hiz);

        auto opaque = g.add("Opaque", {.op = Op::DrawList});
        color = g.write(opaque, color, Access::Color, Load::Clear);
        g.read(opaque, depth, Access::DepthRead);
        g.present(color);
        return std::tuple{hiz.resource, depth.resource};
    };

    SUBCASE("rejects reading uninitialized Hi-Z on frame 0") {
        Graph g;
        (void)buildHiZGraph(g, false, true);
        auto plan = g.compile(34, 18);
        CHECK_FALSE(bool(plan));
        CHECK(plan.error.find("undefined") != std::string::npos);
    }

    SUBCASE("frame 0 discards Undefined Hi-Z and frame 1+ orders WAR and preserves General") {
        Graph g0;
        const auto [hizRes0, depthRes0] = buildHiZGraph(g0, false, false);
        std::vector<State> init0(g0.resources().size());
        init0[hizRes0].layout = Layout::Undefined;
        init0[hizRes0].sampleInGeneral = true;
        auto p0 = g0.compile(34, 18, init0);
        REQUIRE_MESSAGE(bool(p0), p0.error);

        CHECK(p0.lifetimes[hizRes0].width == 17);
        CHECK(p0.lifetimes[hizRes0].height == 9);
        CHECK(p0.finalStates[hizRes0].layout == Layout::General);
        CHECK(p0.finalStates[hizRes0].sampleInGeneral);

        bool sawDepthComputeSample = false;
        uint32_t hizBarriers0 = 0;
        for (const auto& step : p0.steps) {
            for (const auto& b : step.barriers) {
                if (b.resource == depthRes0 && (b.after.accesses & bit(Access::Sample)) &&
                    (b.after.stages & bit(Stage::Compute))) {
                    sawDepthComputeSample = true;
                    CHECK(b.before.layout == Layout::Depth);
                    CHECK(b.after.layout == Layout::DepthReadOnly);
                }
                if (b.resource == hizRes0) {
                    if (hizBarriers0 == 0) {
                        CHECK(b.before.layout == Layout::Undefined);
                        CHECK(b.after.layout == Layout::General);
                        CHECK(b.after.accesses == bit(Access::StorageWrite));
                    } else {
                        CHECK(b.before.layout == Layout::General);
                        CHECK(b.after.layout == Layout::General);
                        CHECK(b.after.accesses == bit(Access::StorageReadWrite));
                    }
                    ++hizBarriers0;
                }
            }
        }
        CHECK(sawDepthComputeSample);
        CHECK(hizBarriers0 == kMips);
        CHECK(std::none_of(p0.edges.begin(), p0.edges.end(), [&](const Edge& e) {
            return e.value.resource == hizRes0 && std::string(e.reason) == "WAR";
        }));

        Graph g1;
        const auto [hizRes1, depthRes1] = buildHiZGraph(g1, true, false);
        std::vector<State> init1(g1.resources().size());
        init1[hizRes1] = p0.finalStates[hizRes0];
        auto p1 = g1.compile(34, 18, init1);
        REQUIRE_MESSAGE(bool(p1), p1.error);

        const auto warIt = std::find_if(p1.edges.begin(), p1.edges.end(), [&](const Edge& e) {
            return e.value.resource == hizRes1 && e.value.number == 1 && std::string(e.reason) == "WAR";
        });
        REQUIRE(warIt != p1.edges.end());
        CHECK(g1.nodes()[warIt->from].name == "ChunkCull");
        CHECK(g1.nodes()[warIt->to].name == "HiZ mip 0");

        for (const auto& step : p1.steps) {
            for (const auto& b : step.barriers) {
                if (b.resource == hizRes1) {
                    CHECK(b.before.layout == Layout::General);
                    CHECK(b.after.layout == Layout::General);
                }
                if (b.resource == depthRes1 && (b.after.accesses & bit(Access::Sample))) {
                    CHECK((b.after.stages & bit(Stage::Compute)) != 0);
                    CHECK(b.after.layout == Layout::DepthReadOnly);
                }
            }
        }
        CHECK(p1.finalStates[hizRes1].layout == Layout::General);
    }
}

TEST_CASE("RenderGraph - Op::Copy buffer to buffer emits TransferDst to HostRead barrier") {
    Graph g;
    auto src = g.importBuffer({10}, 16, true);
    auto dst = g.importBuffer({20}, 16, false);
    auto copy = g.add("Copy count", {.op = Op::Copy});
    g.read(copy, src, Access::TransferSrc);
    dst = g.write(copy, dst, Access::TransferDst, Load::Discard);
    g.read(g.add("Readback", {.op = Op::Export}), dst, Access::HostRead);

    auto plan = g.compile(1, 1);
    REQUIRE_MESSAGE(bool(plan), plan.error);
    REQUIRE(plan.live.size() == 2);
    CHECK(plan.live[0]);
    CHECK(plan.live[1]);

    bool sawHostReadBarrier = false;
    for (const auto& step : plan.steps) {
        for (const auto& b : step.barriers) {
            if (b.resource == dst.resource &&
                (b.before.accesses & bit(Access::TransferDst)) &&
                (b.after.accesses & bit(Access::HostRead))) {
                sawHostReadBarrier = true;
            }
        }
    }
    CHECK(sawHostReadBarrier);
}

TEST_CASE("RenderGraph - depth-only DepthPrepass feeds Opaque pass") {
    Graph g;
    auto color = g.image("Backbuffer", {.source = Source::Swapchain, .format = Format::Surface});
    auto depth = g.image("Scene depth", {.source = Source::SceneDepth, .format = Format::Depth32});

    auto prepass = g.add("DepthPrepass", {
        .op = Op::DrawList,
        .first = Zero::RHI::RenderPass::DepthPrepass,
        .last = Zero::RHI::RenderPass::DepthPrepass
    });
    depth = g.write(prepass, depth, Access::DepthWrite, Load::Clear);

    auto opaque = g.add("Opaque", {
        .op = Op::DrawList,
        .first = Zero::RHI::RenderPass::Opaque,
        .last = Zero::RHI::RenderPass::Sky
    });
    color = g.write(opaque, color, Access::Color, Load::Clear);

    bool opaqueWritesDepth = false;
    SUBCASE("Opaque reads depth (DepthRead)") {
        g.read(opaque, depth, Access::DepthRead);
    }
    SUBCASE("Opaque writes depth (DepthWrite Preserve)") {
        opaqueWritesDepth = true;
        depth = g.write(opaque, depth, Access::DepthWrite, Load::Preserve);
    }
    g.present(color);

    auto plan = g.compile(128, 72);
    REQUIRE_MESSAGE(bool(plan), plan.error);
    REQUIRE(std::ranges::count_if(plan.steps, [](const Step& s) { return s.rendering; }) == 2);

    const auto& step0 = plan.steps[0];
    CHECK(step0.rendering);
    CHECK(step0.color.resource == Invalid);
    CHECK(step0.depth.resource == depth.resource);
    CHECK(step0.depth.load == Load::Clear);
    CHECK(step0.depth.store);
    CHECK_FALSE(step0.depth.readOnly);

    const auto& step1 = plan.steps[1];
    CHECK(step1.rendering);
    CHECK(step1.color.resource == color.resource);
    CHECK(step1.color.load == Load::Clear);
    CHECK(step1.color.store);
    CHECK(step1.depth.resource == depth.resource);
    CHECK(step1.depth.load == Load::Preserve);
    CHECK_FALSE(step1.depth.store);

    bool sawDepthSync = false;
    for (const auto& b : step1.barriers) {
        if (b.resource == depth.resource) {
            sawDepthSync = true;
            CHECK(b.before.layout == Layout::Depth);
            CHECK(b.after.layout == Layout::Depth);
            CHECK((b.before.accesses & bit(Access::DepthWrite)) != 0);
            const Access expectedAfter = opaqueWritesDepth ? Access::DepthWrite : Access::DepthRead;
            CHECK((b.after.accesses & bit(expectedAfter)) != 0);
        }
    }
    CHECK(sawDepthSync);
}

TEST_CASE("RenderGraph - repeated compile reuses scratch buffers identically across topologies and errors") {
    auto statesEqual = [](const State& a, const State& b) {
        return a.accesses == b.accesses && a.stages == b.stages && a.layout == b.layout &&
               a.sampleInGeneral == b.sampleInGeneral && a.visibleReads == b.visibleReads;
    };
    auto attachmentEqual = [](const Attachment& a, const Attachment& b) {
        return a.resource == b.resource && a.load == b.load &&
               a.store == b.store && a.readOnly == b.readOnly;
    };
    auto checkPlansIdentical = [&](const Graph& reused, const Plan& a, const Graph& fresh, const Plan& b) {
        REQUIRE(bool(a) == bool(b));
        CHECK(a.error == b.error);
        CHECK(a.live == b.live);
        REQUIRE(a.lifetimes.size() == b.lifetimes.size());
        for (size_t i = 0; i < a.lifetimes.size(); ++i) {
            CHECK(a.lifetimes[i].first == b.lifetimes[i].first);
            CHECK(a.lifetimes[i].last == b.lifetimes[i].last);
            CHECK(a.lifetimes[i].usages == b.lifetimes[i].usages);
            CHECK(a.lifetimes[i].width == b.lifetimes[i].width);
            CHECK(a.lifetimes[i].height == b.lifetimes[i].height);
        }
        REQUIRE(a.finalStates.size() == b.finalStates.size());
        for (size_t i = 0; i < a.finalStates.size(); ++i)
            CHECK(statesEqual(a.finalStates[i], b.finalStates[i]));
        REQUIRE(a.edges.size() == b.edges.size());
        for (size_t i = 0; i < a.edges.size(); ++i) {
            CHECK(a.edges[i].from == b.edges[i].from);
            CHECK(a.edges[i].to == b.edges[i].to);
            CHECK(a.edges[i].value.resource == b.edges[i].value.resource);
            CHECK(a.edges[i].value.number == b.edges[i].value.number);
            CHECK(std::string(a.edges[i].reason) == std::string(b.edges[i].reason));
        }
        REQUIRE(a.steps.size() == b.steps.size());
        for (size_t i = 0; i < a.steps.size(); ++i) {
            CHECK(a.steps[i].rendering == b.steps[i].rendering);
            CHECK(a.steps[i].passes == b.steps[i].passes);
            CHECK(attachmentEqual(a.steps[i].color, b.steps[i].color));
            CHECK(attachmentEqual(a.steps[i].depth, b.steps[i].depth));
            REQUIRE(a.steps[i].barriers.size() == b.steps[i].barriers.size());
            for (size_t j = 0; j < a.steps[i].barriers.size(); ++j) {
                CHECK(a.steps[i].barriers[j].resource == b.steps[i].barriers[j].resource);
                CHECK(statesEqual(a.steps[i].barriers[j].before, b.steps[i].barriers[j].before));
                CHECK(statesEqual(a.steps[i].barriers[j].after, b.steps[i].barriers[j].after));
            }
        }
        CHECK(reused.dump(a) == fresh.dump(b));
    };

    auto buildSimple = [](Graph& g) {
        auto color = g.image("Color", {.source = Source::Swapchain, .format = Format::Surface});
        auto depth = g.image("Depth", {.source = Source::SceneDepth, .format = Format::Depth32});
        auto opaque = g.add("Opaque", {.op = Op::DrawList});
        color = g.write(opaque, color, Access::Color, Load::Clear);
        depth = g.write(opaque, depth, Access::DepthWrite, Load::Clear);
        g.present(color);
    };
    auto buildComplex = [](Graph& g) {
        auto color = g.image("Color", {.source = Source::Swapchain, .format = Format::Surface});
        auto depth = g.image("Depth", {.source = Source::SceneDepth, .format = Format::Depth32});
        auto shared = g.buffer("Shared", {.bytes = 128});
        auto opaque = g.add("Opaque", {.op = Op::DrawList});
        color = g.write(opaque, color, Access::Color, Load::Clear);
        depth = g.write(opaque, depth, Access::DepthWrite, Load::Clear);
        auto fill = g.add("Fill", {.op = Op::FillBuffer});
        shared = g.write(fill, shared, Access::TransferDst, Load::Discard);

        auto dead = g.image("Dead", {.extent = {.divisor = 2}});
        auto deadPass = g.add("Dead compute", {.op = Op::Dispatch, .pipeline = {1}});
        g.read(deadPass, depth, Access::Sample, Stage::Compute);
        dead = g.write(deadPass, dead, Access::StorageWrite, Load::Discard, Stage::Compute);

        auto leftImg = g.image("Left", {.extent = {.divisor = 2}});
        auto left = g.add("Left compute", {.op = Op::Dispatch, .pipeline = {1}});
        g.read(left, depth, Access::Sample, Stage::Compute);
        g.read(left, shared, Access::StorageRead, Stage::Compute);
        leftImg = g.write(left, leftImg, Access::StorageWrite, Load::Discard, Stage::Compute);

        auto rightImg = g.image("Right", {.extent = {.divisor = 2}});
        auto right = g.add("Right compute", {.op = Op::Dispatch, .pipeline = {2}});
        g.read(right, depth, Access::Sample, Stage::Compute);
        g.read(right, shared, Access::StorageRead, Stage::Compute);
        rightImg = g.write(right, rightImg, Access::StorageWrite, Load::Discard, Stage::Compute);

        auto comp = g.add("Composite", {.op = Op::FullscreenTriangle, .pipeline = {3}});
        g.read(comp, leftImg, Access::Sample, Stage::Fragment);
        g.read(comp, rightImg, Access::Sample, Stage::Fragment);
        g.read(comp, depth, Access::DepthRead);
        color = g.write(comp, color, Access::Color, Load::Preserve);
        g.present(color);
    };
    auto buildCycle = [](Graph& g) {
        auto a = g.add("A", {.op = Op::FillBuffer}, true);
        auto b = g.add("B", {.op = Op::FillBuffer}, true);
        g.after(a, b);
        g.after(b, a);
    };
    auto buildUndefinedRead = [](Graph& g) {
        auto buf = g.buffer("Uninitialized", {.bytes = 64});
        g.read(g.add("Read", {.op = Op::Export}), buf, Access::HostRead);
    };

    Graph reused;

    // 1. Simple graph
    reused.clear();
    buildSimple(reused);
    {
        Graph fresh;
        buildSimple(fresh);
        const auto a = reused.compile(128, 72);
        const auto b = fresh.compile(128, 72);
        REQUIRE_MESSAGE(bool(a), a.error);
        checkPlansIdentical(reused, a, fresh, b);
    }

    // 2. Complex graph with split scope, fan-out, and culled pass
    reused.clear();
    buildComplex(reused);
    {
        Graph fresh;
        buildComplex(fresh);
        const auto a = reused.compile(320, 180);
        const auto b = fresh.compile(320, 180);
        REQUIRE_MESSAGE(bool(a), a.error);
        checkPlansIdentical(reused, a, fresh, b);

        // Compile same graph again with different extent and prior states
        const auto c = reused.compile(129, 97, a.finalStates);
        const auto d = fresh.compile(129, 97, b.finalStates);
        REQUIRE_MESSAGE(bool(c), c.error);
        checkPlansIdentical(reused, c, fresh, d);
    }

    // 3. Error paths must not leak stale scratch state or errors
    reused.clear();
    buildCycle(reused);
    CHECK_FALSE(bool(reused.compile(64, 64)));

    reused.clear();
    buildComplex(reused);
    {
        std::vector<State> badInitial(1);
        CHECK_FALSE(bool(reused.compile(64, 64, badInitial)));
    }

    reused.clear();
    buildUndefinedRead(reused);
    CHECK_FALSE(bool(reused.compile(64, 64)));

    // 4. Smaller valid graph immediately after errors must match a brand-new Graph identically
    reused.clear();
    buildSimple(reused);
    {
        Graph fresh;
        buildSimple(fresh);
        const auto a = reused.compile(64, 64);
        const auto b = fresh.compile(64, 64);
        REQUIRE_MESSAGE(bool(a), a.error);
        checkPlansIdentical(reused, a, fresh, b);
    }

    // 5. Move construction & move assignment keep scratch cleanly usable
    Graph movedConstructed(std::move(reused));
    {
        Graph fresh;
        buildSimple(fresh);
        const auto a = movedConstructed.compile(64, 64);
        const auto b = fresh.compile(64, 64);
        REQUIRE_MESSAGE(bool(a), a.error);
        checkPlansIdentical(movedConstructed, a, fresh, b);
    }
    Graph movedAssigned;
    movedAssigned = std::move(movedConstructed);
    movedAssigned.clear();
    buildComplex(movedAssigned);
    {
        Graph fresh;
        buildComplex(fresh);
        const auto a = movedAssigned.compile(200, 100);
        const auto b = fresh.compile(200, 100);
        REQUIRE_MESSAGE(bool(a), a.error);
        checkPlansIdentical(movedAssigned, a, fresh, b);
    }
}

TEST_CASE("RenderGraph - typed push constant command helpers") {
    struct DispatchParams {
        uint32_t dstIndex;
        uint32_t width;
        float scale;
    };
    struct FullscreenParams {
        float exposure;
        float gamma;
    };
    struct SmallParams {
        uint32_t mode;
    };

    const DispatchParams dp{.dstIndex = 42u, .width = 1280u, .scale = 0.5f};
    const Command dDefault = Graph::makeDispatch({11}, dp);
    CHECK(dDefault.op == Op::Dispatch);
    CHECK(dDefault.pipeline == Zero::PipelineHandle{11});
    CHECK(dDefault.localSize == std::array<uint32_t, 3>{8, 8, 1});
    CHECK(dDefault.constantSize == sizeof(DispatchParams));
    DispatchParams dpOut{};
    std::memcpy(&dpOut, dDefault.constants.data(), sizeof(dpOut));
    CHECK(dpOut.dstIndex == dp.dstIndex);
    CHECK(dpOut.width == dp.width);
    CHECK(dpOut.scale == dp.scale);
    for (size_t i = sizeof(DispatchParams); i < dDefault.constants.size(); ++i)
        CHECK(dDefault.constants[i] == 0u);

    const Command dCustom = Graph::makeDispatch({12}, dp, {16, 4, 2});
    CHECK(dCustom.op == Op::Dispatch);
    CHECK(dCustom.pipeline == Zero::PipelineHandle{12});
    CHECK(dCustom.localSize == std::array<uint32_t, 3>{16, 4, 2});
    CHECK(dCustom.constantSize == sizeof(DispatchParams));

    const FullscreenParams fp{.exposure = 1.25f, .gamma = 2.2f};
    const Command fs = Graph::makeFullscreen({21}, fp);
    CHECK(fs.op == Op::FullscreenTriangle);
    CHECK(fs.pipeline == Zero::PipelineHandle{21});
    CHECK(fs.localSize == std::array<uint32_t, 3>{1, 1, 1});
    CHECK(fs.constantSize == sizeof(FullscreenParams));
    FullscreenParams fpOut{};
    std::memcpy(&fpOut, fs.constants.data(), sizeof(fpOut));
    CHECK(fpOut.exposure == fp.exposure);
    CHECK(fpOut.gamma == fp.gamma);
    for (size_t i = sizeof(FullscreenParams); i < fs.constants.size(); ++i)
        CHECK(fs.constants[i] == 0u);

    Command updated = dDefault;
    const SmallParams sp{.mode = 7u};
    Graph::setConstants(updated, sp);
    CHECK(updated.constantSize == sizeof(SmallParams));
    SmallParams spOut{};
    std::memcpy(&spOut, updated.constants.data(), sizeof(spOut));
    CHECK(spOut.mode == sp.mode);
    std::array<uint8_t, sizeof(DispatchParams)> prevBytes{};
    std::memcpy(prevBytes.data(), &dp, sizeof(dp));
    for (size_t i = sizeof(SmallParams); i < sizeof(DispatchParams); ++i)
        CHECK(updated.constants[i] == prevBytes[i]);

    std::array<uint8_t, sizeof(Command::constants)> full{};
    for (size_t i = 0; i < full.size(); ++i)
        full[i] = static_cast<uint8_t>(i);
    const Command fullCmd = Graph::makeDispatch({31}, full);
    CHECK(fullCmd.constantSize == full.size());
    CHECK(fullCmd.constants == full);

    Graph g;
    auto color = g.image("Color", {.source = Source::Swapchain, .format = Format::Surface});
    auto work = g.image("Work", {.extent = {.divisor = 2}});
    auto dispatch = g.add("Compute", Graph::makeDispatch({11}, dp));
    work = g.write(dispatch, work, Access::StorageWrite, Load::Discard, Stage::Compute);
    g.patch(dispatch, work, Binding::StorageIndex, 0, Stage::Compute);
    g.dispatchCovering(dispatch, work, {8, 8, 1});

    auto composite = g.add("Composite", Graph::makeFullscreen({21}, fp));
    g.read(composite, work, Access::Sample, Stage::Fragment);
    color = g.write(composite, color, Access::Color, Load::Clear);
    g.present(color);

    const auto plan = g.compile(128, 64);
    REQUIRE_MESSAGE(bool(plan), plan.error);
    CHECK(g.nodes()[dispatch.index].command.op == Op::Dispatch);
    CHECK(g.nodes()[dispatch.index].command.constantSize == sizeof(DispatchParams));
    CHECK(g.nodes()[composite.index].command.op == Op::FullscreenTriangle);
    CHECK(g.nodes()[composite.index].command.constantSize == sizeof(FullscreenParams));
}

TEST_CASE("RenderGraph - DepthRead stays DepthReadOnly before DepthWrite Preserve") {
    Graph g;
    auto depth = g.image("Depth", {.source = Source::SceneDepth, .format = Format::Depth32});
    auto aux = g.image("AuxId", {.format = Format::R32UInt});
    auto halfRes = g.image("HalfRes", {.format = Format::R32UInt, .extent = {.divisor = 2}});
    auto color = g.image("Color", {.source = Source::Swapchain, .format = Format::Surface});

    auto prepass = g.add("Depth prepass", {.op = Op::DrawList});
    aux = g.write(prepass, aux, Access::Color, Load::Clear);
    depth = g.write(prepass, depth, Access::DepthWrite, Load::Clear);

    auto halfPass = g.add("Half-res compute", {.op = Op::Dispatch, .pipeline = {1}});
    g.read(halfPass, depth, Access::Sample, Stage::Compute);
    g.read(halfPass, aux, Access::Sample, Stage::Compute);
    halfRes = g.write(halfPass, halfRes, Access::StorageWrite, Load::Discard, Stage::Compute);
    g.dispatchCovering(halfPass, halfRes, {8, 8, 1});

    auto resolve = g.add("Resolve", {.op = Op::FullscreenTriangle, .pipeline = {2}});
    color = g.write(resolve, color, Access::Color, Load::Clear);
    g.read(resolve, depth, Access::DepthRead);
    g.read(resolve, aux, Access::Sample, Stage::Fragment);
    g.read(resolve, halfRes, Access::Sample, Stage::Fragment);

    auto opaque = g.add("Opaque", {.op = Op::DrawList});
    color = g.write(opaque, color, Access::Color, Load::Preserve);
    depth = g.write(opaque, depth, Access::DepthWrite, Load::Preserve);
    g.after(opaque, resolve);
    g.present(color);

    const auto plan = g.compile(128, 72);
    REQUIRE_MESSAGE(bool(plan), plan.error);

    auto findStep = [&](Pass p) -> const Step* {
        for (const auto& s : plan.steps) {
            for (const uint32_t idx : s.passes) {
                if (idx == p.index)
                    return &s;
            }
        }
        return nullptr;
    };

    const Step* prepassStep = findStep(prepass);
    const Step* halfStep = findStep(halfPass);
    const Step* resolveStep = findStep(resolve);
    const Step* opaqueStep = findStep(opaque);
    REQUIRE(prepassStep != nullptr);
    REQUIRE(halfStep != nullptr);
    REQUIRE(resolveStep != nullptr);
    REQUIRE(opaqueStep != nullptr);

    CHECK_FALSE(prepassStep->depth.readOnly);
    CHECK(prepassStep->depth.store);
    CHECK(resolveStep->depth.readOnly);
    CHECK_FALSE(opaqueStep->depth.readOnly);
    CHECK(opaqueStep->depth.load == Load::Preserve);
    CHECK(resolveStep != opaqueStep);

    int depthToReadOnly = 0;
    int readOnlyToDepth = 0;
    for (const auto& s : plan.steps) {
        for (const auto& b : s.barriers) {
            if (b.resource != depth.resource)
                continue;
            if (b.before.layout == Layout::Depth && b.after.layout == Layout::DepthReadOnly) {
                ++depthToReadOnly;
                CHECK((b.after.stages & bit(Stage::Compute)) != 0);
                CHECK((b.after.accesses & bit(Access::Sample)) != 0);
                CHECK((b.after.accesses & bit(Access::DepthRead)) != 0);
            } else if (b.before.layout == Layout::DepthReadOnly && b.after.layout == Layout::Depth) {
                ++readOnlyToDepth;
                CHECK(&s == opaqueStep);
                CHECK((b.before.stages & bit(Stage::Compute)) != 0);
                CHECK((b.before.stages & bit(Stage::Fixed)) != 0);
                CHECK((b.before.accesses & bit(Access::DepthWrite)) != 0);
                CHECK((b.after.accesses & bit(Access::DepthWrite)) != 0);
            }
        }
    }
    CHECK(depthToReadOnly == 1);
    CHECK(readOnlyToDepth == 1);

    bool sawHalfWar = false;
    bool sawResolveWar = false;
    for (const auto& e : plan.edges) {
        if (e.to == opaque.index && e.from == halfPass.index)
            sawHalfWar = true;
        if (e.to == opaque.index && e.from == resolve.index)
            sawResolveWar = true;
    }
    CHECK(sawHalfWar);
    CHECK(sawResolveWar);
}
