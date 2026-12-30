#include <doctest.h>
#include <Engine/Window.h>
#include <Engine/Graphics/RenderInterface.h>
#include <Engine/Graphics/ImageDesc.h>
#include <Engine/Graphics/FrameData.h>
#include <Engine/Scene/SceneManager.h>
#include "Graphics/Renderer/Renderer.h"
#include "Graphics/Renderer/RenderInterfaceImpl.h"
#include "Graphics/core/Buffer.h"

#include "RgSceneVert.spv.h"
#include "RgSceneFrag.spv.h"
#include "RgDepthVisComp.spv.h"
#include "RgChainComp.spv.h"
#include "RgCompositeVert.spv.h"
#include "RgCompositeFrag.spv.h"
#include "RgFragDepthVert.spv.h"
#include "RgFragDepthFrag.spv.h"
#include "RgOutlineComp.spv.h"
#include "RgHistoryComp.spv.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

namespace
{
    using namespace Zero;
    using namespace Zero::RG;

    struct DepthVisPush
    {
        uint32_t depthIndex = 0;
        uint32_t outputIndex = 0;
        uint32_t outWidth = 0;
        uint32_t outHeight = 0;
        float hdrScale = 1.0f;
        uint32_t pad[3]{};
    };
    static_assert(sizeof(DepthVisPush) == 32);

    struct ChainPush
    {
        uint32_t inputIndex = 0;
        uint32_t outputIndex = 0;
        uint32_t outWidth = 0;
        uint32_t outHeight = 0;
    };
    static_assert(sizeof(ChainPush) == 16);

    struct CompositePush
    {
        uint32_t inputIndex = 0;
        uint32_t samplerIndex = 0;
        float alpha = 1.0f;
        float exposure = 1.0f;
        float tint[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
    };
    static_assert(sizeof(CompositePush) == 32);

    struct FragDepthPush
    {
        uint32_t depthIndex = 0;
        uint32_t pad[3]{};
    };
    static_assert(sizeof(FragDepthPush) == 16);

    struct OutlinePush
    {
        uint32_t depthIndex = 0;
        uint32_t outputIndex = 0;
        uint32_t outWidth = 0;
        uint32_t outHeight = 0;
    };
    static_assert(sizeof(OutlinePush) == 16);

    struct HistoryPush
    {
        uint32_t depthIndex = 0;
        uint32_t prevHistoryIndex = 0;
        uint32_t nextHistoryIndex = 0;
        uint32_t outWidth = 0;
        uint32_t outHeight = 0;
        uint32_t hasHistory = 0;
        float injectValue = 0.0f;
        uint32_t pad0 = 0;
    };
    static_assert(sizeof(HistoryPush) == 32);

    float HalfToFloat(uint16_t h) noexcept
    {
        const uint32_t sign = (uint32_t(h) & 0x8000u) << 16;
        const uint32_t exp  = (uint32_t(h) >> 10) & 0x1Fu;
        const uint32_t mant = uint32_t(h) & 0x03FFu;
        uint32_t bits = 0;
        if (exp == 0)
        {
            if (mant == 0)
            {
                bits = sign;
            }
            else
            {
                uint32_t m = mant;
                int e = -14;
                while ((m & 0x0400u) == 0) { m <<= 1; --e; }
                m &= 0x03FFu;
                bits = sign | (uint32_t(e + 127) << 23) | (m << 13);
            }
        }
        else if (exp == 31)
        {
            bits = sign | 0x7F800000u | (mant << 13);
        }
        else
        {
            bits = sign | ((exp + 112u) << 23) | (mant << 13);
        }
        float f = 0.0f;
        std::memcpy(&f, &bits, sizeof(f));
        return f;
    }

    struct RgbaF32 { float r, g, b, a; };

    RgbaF32 SampleHalfImage(const std::vector<uint8_t>& bytes, uint32_t w, uint32_t x, uint32_t y)
    {
        const size_t idx = (size_t(y) * w + x) * 8u;
        uint16_t h[4]{};
        std::memcpy(h, bytes.data() + idx, sizeof(h));
        return { HalfToFloat(h[0]), HalfToFloat(h[1]), HalfToFloat(h[2]), HalfToFloat(h[3]) };
    }

    struct RgbaU8 { uint8_t r, g, b, a; };

    RgbaU8 SampleCaptured(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t x, uint32_t y)
    {
        const size_t idx = (size_t(y) * w + x) * 4u;
        return { rgba[idx + 0], rgba[idx + 1], rgba[idx + 2], rgba[idx + 3] };
    }

    struct RgTestFixture
    {
        Window window;
        uint64_t frameIndex = 0;

        PipelineHandle scenePipe{};
        PipelineHandle depthVisPipe{};
        PipelineHandle chainPipe{};
        PipelineHandle compositePipe{};
        PipelineHandle badDepthWriteCompositePipe{};
        PipelineHandle fragDepthPipe{};
        PipelineHandle outlinePipe{};
        PipelineHandle historyPipe{};

        RgTestFixture(uint32_t width, uint32_t height, const char* title)
            : window(WindowProps(title, BackendType::Vulkan, width, height, false, false, false, false))
        {
            Renderer::Get().Init(RHI::API::Vulkan, &window);
            SceneManager::Get().Init();
            auto& ri = RenderInterface::Get();

            {
                GraphicsPipelineDesc desc{};
                desc.debugName = "RgTestScene";
                desc.shaders.vertex.spvData = kRgSceneVert;
                desc.shaders.vertex.spvSize = sizeof(kRgSceneVert);
                desc.shaders.fragment.spvData = kRgSceneFrag;
                desc.shaders.fragment.spvSize = sizeof(kRgSceneFrag);
                desc.rasterizerState.cullMode = CullMode::None;
                desc.depthStencilState.depthTestEnable = true;
                desc.depthStencilState.depthWriteEnable = true;
                desc.depthStencilState.depthCompareOp = CompareOp::Less;
                desc.renderTargetLayout.colorCount = 1;
                desc.renderTargetLayout.colorFormats[0] = PixelFormat::BGRA8_UNorm_sRGB;
                desc.renderTargetLayout.depthStencilFormat = PixelFormat::D32_Float;
                scenePipe = ri.CreateGraphicsPipeline(desc);
            }
            {
                ComputePipelineDesc desc{};
                desc.debugName = "RgTestDepthVis";
                desc.computeShader.spvData = kRgDepthVisComp;
                desc.computeShader.spvSize = sizeof(kRgDepthVisComp);
                desc.pushConstants.push_back({ ShaderStageFlag::Compute, 0, sizeof(DepthVisPush) });
                depthVisPipe = ri.CreateComputePipeline(desc);
            }
            {
                ComputePipelineDesc desc{};
                desc.debugName = "RgTestChain";
                desc.computeShader.spvData = kRgChainComp;
                desc.computeShader.spvSize = sizeof(kRgChainComp);
                desc.pushConstants.push_back({ ShaderStageFlag::Compute, 0, sizeof(ChainPush) });
                chainPipe = ri.CreateComputePipeline(desc);
            }
            {
                GraphicsPipelineDesc desc{};
                desc.debugName = "RgTestComposite";
                desc.shaders.vertex.spvData = kRgCompositeVert;
                desc.shaders.vertex.spvSize = sizeof(kRgCompositeVert);
                desc.shaders.fragment.spvData = kRgCompositeFrag;
                desc.shaders.fragment.spvSize = sizeof(kRgCompositeFrag);
                desc.rasterizerState.cullMode = CullMode::None;
                desc.depthStencilState.depthTestEnable = false;
                desc.depthStencilState.depthWriteEnable = false;
                desc.blendState = BlendState::AlphaBlend();
                desc.renderTargetLayout.colorCount = 1;
                desc.renderTargetLayout.colorFormats[0] = PixelFormat::BGRA8_UNorm_sRGB;
                desc.renderTargetLayout.depthStencilFormat = PixelFormat::D32_Float;
                desc.pushConstants.push_back({ ShaderStageFlag::Fragment, 0, sizeof(CompositePush) });
                compositePipe = ri.CreateGraphicsPipeline(desc);
            }
            {
                // Deliberately writes depth so we can verify read-only depth scope rejection.
                GraphicsPipelineDesc desc{};
                desc.debugName = "RgTestBadDepthWriteComposite";
                desc.shaders.vertex.spvData = kRgCompositeVert;
                desc.shaders.vertex.spvSize = sizeof(kRgCompositeVert);
                desc.shaders.fragment.spvData = kRgCompositeFrag;
                desc.shaders.fragment.spvSize = sizeof(kRgCompositeFrag);
                desc.rasterizerState.cullMode = CullMode::None;
                desc.depthStencilState.depthTestEnable = true;
                desc.depthStencilState.depthWriteEnable = true;
                desc.depthStencilState.depthCompareOp = CompareOp::Always;
                desc.blendState = BlendState::AlphaBlend();
                desc.renderTargetLayout.colorCount = 1;
                desc.renderTargetLayout.colorFormats[0] = PixelFormat::BGRA8_UNorm_sRGB;
                desc.renderTargetLayout.depthStencilFormat = PixelFormat::D32_Float;
                desc.pushConstants.push_back({ ShaderStageFlag::Fragment, 0, sizeof(CompositePush) });
                badDepthWriteCompositePipe = ri.CreateGraphicsPipeline(desc);
            }
            {
                GraphicsPipelineDesc desc{};
                desc.debugName = "RgTestFragDepth";
                desc.shaders.vertex.spvData = kRgFragDepthVert;
                desc.shaders.vertex.spvSize = sizeof(kRgFragDepthVert);
                desc.shaders.fragment.spvData = kRgFragDepthFrag;
                desc.shaders.fragment.spvSize = sizeof(kRgFragDepthFrag);
                desc.rasterizerState.cullMode = CullMode::None;
                desc.depthStencilState.depthTestEnable = true;
                desc.depthStencilState.depthWriteEnable = false;
                desc.depthStencilState.depthCompareOp = CompareOp::Less;
                desc.blendState = BlendState::Opaque();
                desc.renderTargetLayout.colorCount = 1;
                desc.renderTargetLayout.colorFormats[0] = PixelFormat::BGRA8_UNorm_sRGB;
                desc.renderTargetLayout.depthStencilFormat = PixelFormat::D32_Float;
                desc.pushConstants.push_back({ ShaderStageFlag::Fragment, 0, sizeof(FragDepthPush) });
                fragDepthPipe = ri.CreateGraphicsPipeline(desc);
            }
            {
                ComputePipelineDesc desc{};
                desc.debugName = "RgTestOutline";
                desc.computeShader.spvData = kRgOutlineComp;
                desc.computeShader.spvSize = sizeof(kRgOutlineComp);
                desc.pushConstants.push_back({ ShaderStageFlag::Compute, 0, sizeof(OutlinePush) });
                outlinePipe = ri.CreateComputePipeline(desc);
            }
            {
                ComputePipelineDesc desc{};
                desc.debugName = "RgTestHistory";
                desc.computeShader.spvData = kRgHistoryComp;
                desc.computeShader.spvSize = sizeof(kRgHistoryComp);
                desc.pushConstants.push_back({ ShaderStageFlag::Compute, 0, sizeof(HistoryPush) });
                historyPipe = ri.CreateComputePipeline(desc);
            }

            // Pump one blank frame so all pipelines materialize.
            SubmitEmpty();
            Renderer::Get().WaitIdle();
            REQUIRE(ri.IsReady(scenePipe));
            REQUIRE(ri.IsReady(depthVisPipe));
            REQUIRE(ri.IsReady(chainPipe));
            REQUIRE(ri.IsReady(compositePipe));
            REQUIRE(ri.IsReady(badDepthWriteCompositePipe));
            REQUIRE(ri.IsReady(fragDepthPipe));
            REQUIRE(ri.IsReady(outlinePipe));
            REQUIRE(ri.IsReady(historyPipe));
        }

        ~RgTestFixture()
        {
            Renderer::Get().WaitIdle();
            Renderer::Get().Shutdown();
            SceneManager::Get().Shutdown();
        }

        FrameData* BeginWithScene()
        {
            Renderer::Get().RequestFrame();
            FrameData* frame = SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
            RHI::DrawPacket packet{};
            packet.sortKey = RHI::CreateSortKey(RHI::RenderPass::Opaque, 0, scenePipe.GetIndex(), 0, 0.0f);
            packet.geometryId = 0xFFu;
            packet.cmdType = static_cast<uint8_t>(RHI::DrawCmdType::Arrays);
            packet.arrays.vertexCount = 12;
            packet.arrays.firstVertex = 0;
            frame->drawPackets.push_back(packet);
            return frame;
        }

        void SubmitEmpty()
        {
            Renderer::Get().RequestFrame();
            FrameData* frame = SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
            Renderer::Get().SubmitFrame(frame);
        }

        // Game-level reusable effect builder (Effect 1: half-res depth visualization + filtered composite)
        Image AddDepthVis(Graph& g, Image color, Image depth, float hdrScale, float alpha,
                          float exposure, std::array<float, 4> tint, bool attachComposite = true) const
        {
            auto target = g.image("DepthVis", { .format = Format::RGBA16F, .extent = { .divisor = 2 } });
            DepthVisPush dpc{};
            dpc.hdrScale = hdrScale;
            Command rayCmd{ .op = Op::Dispatch, .pipeline = depthVisPipe, .constantSize = sizeof(dpc) };
            std::memcpy(rayCmd.constants.data(), &dpc, sizeof(dpc));
            auto ray = g.add("DepthVis compute", rayCmd);
            g.read(ray, depth, Access::Sample, Stage::Compute);
            target = g.write(ray, target, Access::StorageWrite, Load::Discard, Stage::Compute);
            g.patch(ray, depth, Binding::SampledIndex, offsetof(DepthVisPush, depthIndex), Stage::Compute);
            g.patch(ray, target, Binding::StorageIndex, offsetof(DepthVisPush, outputIndex), Stage::Compute);
            g.patch(ray, target, Binding::Width, offsetof(DepthVisPush, outWidth), Stage::Compute);
            g.patch(ray, target, Binding::Height, offsetof(DepthVisPush, outHeight), Stage::Compute);
            g.dispatchCovering(ray, target, { 8, 8, 1 });

            if (!attachComposite)
                return color;

            CompositePush cpc{};
            cpc.samplerIndex = static_cast<uint32_t>(SamplerId::LinearClamp);
            cpc.alpha = alpha;
            cpc.exposure = exposure;
            std::memcpy(cpc.tint, tint.data(), sizeof(cpc.tint));
            Command blendCmd{ .op = Op::FullscreenTriangle, .pipeline = compositePipe, .constantSize = sizeof(cpc) };
            std::memcpy(blendCmd.constants.data(), &cpc, sizeof(cpc));
            auto blend = g.add("DepthVis composite", blendCmd);
            g.read(blend, target, Access::Sample, Stage::Fragment);
            g.read(blend, depth, Access::DepthRead);
            g.patch(blend, target, Binding::SampledIndex, offsetof(CompositePush, inputIndex), Stage::Fragment);
            return g.write(blend, color, Access::Color, Load::Preserve);
        }

        // Game-level reusable effect builder (Effect 2: half-res depth outline — zero engine edits!)
        Image AddDepthOutline(Graph& g, Image color, Image depth, float alpha,
                              std::array<float, 4> tint, bool attachComposite = true) const
        {
            auto mask = g.image("DepthOutline", { .format = Format::RGBA16F, .extent = { .divisor = 2 } });
            Command outCmd{ .op = Op::Dispatch, .pipeline = outlinePipe, .constantSize = sizeof(OutlinePush) };
            auto comp = g.add("DepthOutline compute", outCmd);
            g.read(comp, depth, Access::Sample, Stage::Compute);
            mask = g.write(comp, mask, Access::StorageWrite, Load::Discard, Stage::Compute);
            g.patch(comp, depth, Binding::SampledIndex, offsetof(OutlinePush, depthIndex), Stage::Compute);
            g.patch(comp, mask, Binding::StorageIndex, offsetof(OutlinePush, outputIndex), Stage::Compute);
            g.patch(comp, mask, Binding::Width, offsetof(OutlinePush, outWidth), Stage::Compute);
            g.patch(comp, mask, Binding::Height, offsetof(OutlinePush, outHeight), Stage::Compute);
            g.dispatchCovering(comp, mask, { 8, 8, 1 });

            if (!attachComposite)
                return color;

            CompositePush cpc{};
            cpc.samplerIndex = static_cast<uint32_t>(SamplerId::LinearClamp);
            cpc.alpha = alpha;
            cpc.exposure = 1.0f;
            std::memcpy(cpc.tint, tint.data(), sizeof(cpc.tint));
            Command blendCmd{ .op = Op::FullscreenTriangle, .pipeline = compositePipe, .constantSize = sizeof(cpc) };
            std::memcpy(blendCmd.constants.data(), &cpc, sizeof(cpc));
            auto blend = g.add("DepthOutline composite", blendCmd);
            g.read(blend, mask, Access::Sample, Stage::Fragment);
            g.read(blend, depth, Access::DepthRead);
            g.patch(blend, mask, Binding::SampledIndex, offsetof(CompositePush, inputIndex), Stage::Fragment);
            return g.write(blend, color, Access::Color, Load::Preserve);
        }
    };
}

TEST_CASE("Vulkan RenderGraph - indexed packets cannot inherit another draw's index buffer")
{
    RgTestFixture fx(64, 64, "RGIndexBinding");
    auto& ri = RenderInterface::Get();
    const uint32_t indices[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    auto desc = BufferDesc::Index(sizeof(indices));
    desc.initialData = indices;
    desc.initialDataSize = sizeof(indices);
    auto ib = ri.CreateBuffer(desc);
    ri.ArmFrameCapture();
    auto* frame = fx.BeginWithScene();
    const auto opaque = frame->BeginSceneGraph().opaque;
    frame->graph.read(opaque, frame->graph.importBuffer(ib), Access::Index);
    frame->geometryTable.push_back({{}, ib});
    auto& left = frame->drawPackets.back();
    left.geometryId = static_cast<uint32_t>(frame->geometryTable.size() - 1);
    left.cmdType = static_cast<uint8_t>(RHI::DrawCmdType::Indexed);
    left.indexed = {6, 0, 0};
    auto missing = left;
    missing.sortKey = RHI::CreateSortKey(RHI::RenderPass::Opaque, 1, fx.scenePipe.GetIndex(), 0, 0.f);
    missing.geometryId = 0xff;
    missing.indexed.firstIndex = 6;
    frame->drawPackets.push_back(missing);
    Renderer::Get().SubmitFrame(frame);
    Renderer::Get().WaitIdle();
    std::vector<uint8_t> pixels;
    uint32_t w = 0, h = 0;
    REQUIRE(ri.ReadCapturedFrame(pixels, w, h));
    const auto drawn = SampleCaptured(pixels, w, w / 4, h / 2);
    const auto clear = SampleCaptured(pixels, w, w / 2, h / 2);
    const auto right = SampleCaptured(pixels, w, 3 * w / 4, h / 2);
    CHECK(drawn.b > drawn.g + 80);
    CHECK(right.g == clear.g);
    CHECK(right.b == clear.b);
    ri.DestroyBuffer(ib);
}

TEST_CASE("Vulkan RenderGraph - malformed capture falls back and the next capture succeeds")
{
    RgTestFixture fx(64, 64, "RGCaptureRecovery");
    auto& renderer = Renderer::Get();
    auto& ri = RenderInterface::Get();
    std::vector<uint8_t> pixels;
    uint32_t width = 0, height = 0;
    ri.ArmFrameCapture();
    auto* invalid = fx.BeginWithScene();
    invalid->graph.add("Undeclared capture", {.op = Op::Capture});
    renderer.SubmitFrame(invalid);
    renderer.WaitIdle();
    CHECK(ri.GetRenderGraphStats().fallbackCount == 1);
    CHECK_FALSE(ri.ReadCapturedFrame(pixels, width, height));
    fx.SubmitEmpty();
    renderer.WaitIdle();
    CHECK_FALSE(ri.ReadCapturedFrame(pixels, width, height));

    ri.ArmFrameCapture();
    renderer.SubmitFrame(fx.BeginWithScene());
    renderer.WaitIdle();
    REQUIRE(ri.ReadCapturedFrame(pixels, width, height));
    CHECK(pixels.size() == size_t(width) * height * 4);
    CHECK(ri.GetRenderGraphStats().fallbackCount == 1);
}

TEST_CASE("Vulkan RenderGraph - upload after an in-flight graph reader")
{
    RgTestFixture fx(64, 64, "RGBufferUpload");
    auto& renderer = Renderer::Get();
    auto& ri = RenderInterface::Get();
    const uint32_t first = 0x11223344, second = 0x55667788;
    BufferDesc source{.size = sizeof(first), .usage = BufferUsage::TransferSrc | BufferUsage::TransferDst,
                      .initialData = &first, .initialDataSize = sizeof(first)};
    SUBCASE("staging copy") {}
    SUBCASE("mapped upload") { source.memory = MemoryDomain::CPUtoGPU; }
    const auto src = ri.CreateBuffer(source);
    auto copy = [&]() {
        const auto dst = ri.CreateBuffer({.size = sizeof(first), .usage = BufferUsage::TransferDst,
                                          .memory = MemoryDomain::GPUtoCPU});
        auto* frame = fx.BeginWithScene();
        auto& g = frame->graph;
        auto pass = g.add("Read source", {.op = Op::Copy});
        g.read(pass, g.importBuffer(src), Access::TransferSrc);
        auto output = g.write(pass, g.importBuffer(dst, 0, false), Access::TransferDst, Load::Discard);
        g.read(g.add("Readback", {.op = Op::Export}), output, Access::HostRead);
        renderer.SubmitFrame(frame);
        return dst;
    };

    // Wait only until the renderer has consumed the first batch of resource requests.
    // The second update must land in the next submission without a GPU idle wait.
    const auto baseline = ri.GetRenderGraphStats().lastBarrierCount;
    const auto before = copy();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (ri.GetRenderGraphStats().lastBarrierCount == baseline && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    const auto firstBarriers = ri.GetRenderGraphStats().lastBarrierCount;
    REQUIRE(firstBarriers > baseline);
    ri.UpdateBuffer(src, {&second, sizeof(second)});
    const auto after = copy();
    renderer.WaitIdle();
    CHECK(ri.GetRenderGraphStats().fallbackCount == 0);
    if (source.memory == MemoryDomain::GPU)
        CHECK(ri.GetRenderGraphStats().lastBarrierCount == firstBarriers + 1);
    for (auto [handle, expected] : {std::pair{before, first}, std::pair{after, second}}) {
        uint32_t value = 0;
        REQUIRE(ri.ReadMappedBuffer(handle, &value, sizeof(value)));
        CHECK(value == expected);
        uint32_t oob = 0;
        CHECK_FALSE(ri.ReadMappedBuffer(handle, &oob, sizeof(oob), 1));
        CHECK_FALSE(ri.ReadMappedBuffer(handle, &oob, sizeof(oob) + 1));
        CHECK_FALSE(ri.ReadMappedBuffer(handle, &oob, 0));
        CHECK_FALSE(ri.ReadMappedBuffer(handle, nullptr, sizeof(oob)));
        ri.DestroyBuffer(handle);
        CHECK_FALSE(ri.ReadMappedBuffer(handle, &oob, sizeof(oob)));
    }
    uint32_t dummy = 0;
    CHECK_FALSE(ri.ReadMappedBuffer({}, &dummy, sizeof(dummy)));
    CHECK_FALSE(ri.ReadMappedBuffer(BufferHandle{0xDEAD0001u}, &dummy, sizeof(dummy)));
    if (source.memory == MemoryDomain::GPU)
        CHECK_FALSE(ri.ReadMappedBuffer(src, &dummy, sizeof(dummy)));
    ri.DestroyBuffer(src);
}

TEST_CASE("Vulkan RenderGraph - ReadMappedBuffer reads offset bytes and rejects stale or GPU-only handles")
{
    RgTestFixture fx(64, 64, "RGReadMappedBuffer");
    auto& renderer = Renderer::Get();
    auto& ri = RenderInterface::Get();

    const uint32_t payload[4] = { 0x10203040u, 0x50607080u, 0x90A0B0C0u, 0xD0E0F001u };
    BufferDesc srcDesc{
        .size = sizeof(payload),
        .usage = BufferUsage::TransferSrc | BufferUsage::TransferDst,
        .memory = MemoryDomain::GPU,
        .initialData = payload,
        .initialDataSize = sizeof(payload)
    };
    const BufferHandle src = ri.CreateBuffer(srcDesc);
    const BufferHandle dst = ri.CreateBuffer({
        .size = sizeof(payload),
        .usage = BufferUsage::TransferDst,
        .memory = MemoryDomain::GPUtoCPU
    });

    auto* frame = fx.BeginWithScene();
    auto& g = frame->graph;
    auto copy = g.add("Copy payload", {.op = Op::Copy});
    g.read(copy, g.importBuffer(src), Access::TransferSrc);
    auto out = g.write(copy, g.importBuffer(dst, sizeof(payload), false), Access::TransferDst, Load::Discard);
    g.read(g.add("Host readback", {.op = Op::Export}), out, Access::HostRead);
    renderer.SubmitFrame(frame);
    renderer.WaitIdle();

    uint32_t readAll[4]{};
    REQUIRE(ri.ReadMappedBuffer(dst, readAll, sizeof(readAll)));
    for (int i = 0; i < 4; ++i)
        CHECK(readAll[i] == payload[i]);

    uint32_t word2 = 0;
    REQUIRE(ri.ReadMappedBuffer(dst, &word2, sizeof(word2), 2 * sizeof(uint32_t)));
    CHECK(word2 == payload[2]);

    CHECK_FALSE(ri.ReadMappedBuffer(dst, &word2, sizeof(word2), UINT64_MAX - 1));
    CHECK_FALSE(ri.ReadMappedBuffer(src, &word2, sizeof(word2)));

    const BufferHandle stale = dst;
    ri.DestroyBuffer(dst);
    ri.DestroyBuffer(src);
    CHECK_FALSE(ri.ReadMappedBuffer(stale, &word2, sizeof(word2)));
}

TEST_CASE("Vulkan RenderGraph - WriteMappedBuffer writes coherent CPUtoGPU offsets and rejects invalid calls")
{
    RgTestFixture fx(64, 64, "RGWriteMappedBuffer");
    auto& renderer = Renderer::Get();
    auto& ri = RenderInterface::Get();

    const uint32_t initial[4] = { 0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u };
    const uint32_t patchedWord = 0xAABBCCDDu;
    const BufferHandle upload = ri.CreateBuffer({
        .size = sizeof(initial),
        .usage = BufferUsage::TransferSrc | BufferUsage::TransferDst,
        .memory = MemoryDomain::CPUtoGPU
    });
    const BufferHandle gpuOnly = ri.CreateBuffer({
        .size = sizeof(initial),
        .usage = BufferUsage::TransferSrc | BufferUsage::TransferDst,
        .memory = MemoryDomain::GPU
    });
    const BufferHandle readback = ri.CreateBuffer({
        .size = sizeof(initial),
        .usage = BufferUsage::TransferDst,
        .memory = MemoryDomain::GPUtoCPU
    });

    fx.SubmitEmpty();
    renderer.WaitIdle();
    REQUIRE(ri.IsReady(upload));
    REQUIRE(ri.IsReady(gpuOnly));
    REQUIRE(ri.IsReady(readback));

    REQUIRE(ri.WriteMappedBuffer(upload, initial, sizeof(initial)));
    REQUIRE(ri.WriteMappedBuffer(upload, &patchedWord, sizeof(patchedWord), 2 * sizeof(uint32_t)));

    CHECK_FALSE(ri.WriteMappedBuffer(gpuOnly, &patchedWord, sizeof(patchedWord)));
    CHECK_FALSE(ri.WriteMappedBuffer(readback, &patchedWord, sizeof(patchedWord)));
    CHECK_FALSE(ri.WriteMappedBuffer(upload, nullptr, sizeof(patchedWord)));
    CHECK_FALSE(ri.WriteMappedBuffer(upload, &patchedWord, 0));
    CHECK_FALSE(ri.WriteMappedBuffer(upload, &patchedWord, sizeof(patchedWord), sizeof(initial) - 2));
    CHECK_FALSE(ri.WriteMappedBuffer(upload, initial, sizeof(initial) + 1));
    CHECK_FALSE(ri.WriteMappedBuffer(upload, &patchedWord, sizeof(patchedWord), UINT64_MAX - 1));
    CHECK_FALSE(ri.WriteMappedBuffer({}, &patchedWord, sizeof(patchedWord)));
    CHECK_FALSE(ri.WriteMappedBuffer(BufferHandle{ 0xDEAD0001u }, &patchedWord, sizeof(patchedWord)));

    uint32_t forbiddenRead = 0;
    CHECK_FALSE(ri.ReadMappedBuffer(upload, &forbiddenRead, sizeof(forbiddenRead)));

    auto* frame = fx.BeginWithScene();
    auto& g = frame->graph;
    auto copy = g.add("Copy mapped upload", { .op = Op::Copy });
    g.read(copy, g.importBuffer(upload, sizeof(initial), true), Access::TransferSrc);
    auto out = g.write(copy, g.importBuffer(readback, sizeof(initial), false), Access::TransferDst, Load::Discard);
    g.read(g.add("Host readback", { .op = Op::Export }), out, Access::HostRead);
    renderer.SubmitFrame(frame);
    renderer.WaitIdle();

    uint32_t result[4]{};
    REQUIRE(ri.ReadMappedBuffer(readback, result, sizeof(result)));
    CHECK(result[0] == initial[0]);
    CHECK(result[1] == initial[1]);
    CHECK(result[2] == patchedWord);
    CHECK(result[3] == initial[3]);

    const BufferHandle staleUpload = upload;
    ri.DestroyBuffer(upload);
    ri.DestroyBuffer(gpuOnly);
    ri.DestroyBuffer(readback);
    CHECK_FALSE(ri.WriteMappedBuffer(staleUpload, &patchedWord, sizeof(patchedWord)));
}

TEST_CASE("Vulkan RenderGraph - baseline parity, Option B depth vis, HDR readback and filtered composite")
{
    // Odd extent exercises ceil(view / 2) half-resolution mapping (65 x 49).
    RgTestFixture fx(129, 97, "RGDepthVisTest");
    auto& ri = RenderInterface::Get();
    REQUIRE(ri.SupportsSceneDepthSampling());
    REQUIRE(ri.SupportsStorageImages());

    // 1. Baseline unsplit frame: 1 scope, 0 transient bytes, blue left / green right / clear center.
    {
        ri.ArmFrameCapture();
        FrameData* frame = fx.BeginWithScene();
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();

        const auto stats = ri.GetRenderGraphStats();
        CHECK(stats.lastScopeCount == 1);
        CHECK(stats.lastTransientBytes == 0);
        CHECK(stats.fallbackCount == 0);

        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        REQUIRE(ri.ReadCapturedFrame(rgba, w, h));
        REQUIRE(w > 0);
        REQUIRE(h > 0);

        const auto nearPx = SampleCaptured(rgba, w, w / 4, h / 2);
        const auto farPx  = SampleCaptured(rgba, w, (w * 3) / 4, h / 2);
        CHECK(nearPx.b > nearPx.g + 80);
        CHECK(farPx.g > farPx.b + 80);
    }

    // 2. Half-res Option B depth visualization + filtered composite.
    {
        ri.ArmFrameCapture();
        FrameData* frame = fx.BeginWithScene();
        auto& scene = frame->BeginSceneGraph();
        scene.color = fx.AddDepthVis(frame->graph, scene.color, scene.depth,
                                     1.0f, 1.0f, 1.0f, { 1.0f, 1.0f, 1.0f, 1.0f });
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();

        const auto stats = ri.GetRenderGraphStats();
        CHECK(stats.lastScopeCount == 2);
        CHECK(stats.lastTransientBytes > 0);
        CHECK(stats.fallbackCount == 0);

        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        REQUIRE(ri.ReadCapturedFrame(rgba, w, h));
        const uint32_t expectedHalfW = (w + 1) / 2;
        const uint32_t expectedHalfH = (h + 1) / 2;
        CHECK(stats.lastTransientBytes == uint64_t(expectedHalfW) * expectedHalfH * 8ull);

        const auto nearPx = SampleCaptured(rgba, w, w / 4, h / 2);
        const auto farPx  = SampleCaptured(rgba, w, (w * 3) / 4, h / 2);
        const auto bgPx   = SampleCaptured(rgba, w, w / 2, h / 2);
        // Near quad (d=0.25): G=(1-0.25)=0.75 > R=0.25; Far quad (d=0.75): R=0.75 > G=0.25; BG (d=1.0): R=1.0, G=0, B=0
        CHECK(nearPx.g > nearPx.r + 40);
        CHECK(farPx.r > farPx.g + 40);
        CHECK(bgPx.r > 200);
        CHECK(bgPx.g < 10);
        CHECK(bgPx.b < 10);
    }

    // 3. Direct HDR > 1.0 RGBA16F verification BEFORE display conversion via persistent StorageTarget readback.
    {
        const auto [fbW, fbH] = fx.window.GetFrameBufferSize();
        const uint32_t halfW = (fbW + 1) / 2;
        const uint32_t halfH = (fbH + 1) / 2;

        ImageDesc desc = ImageDesc::StorageTarget(halfW, halfH, PixelFormat::RGBA16_Float);
        desc.usage = desc.usage | ImageUsage::CopySrc;
        desc.debugName = "HdrDepthReadback";
        TextureHandle hdrTex = ri.CreateTexture(desc);
        REQUIRE(hdrTex.IsValid());
        fx.SubmitEmpty();
        Renderer::Get().WaitIdle();
        REQUIRE(ri.IsReady(hdrTex));

        FrameData* frame = fx.BeginWithScene();
        auto& g = frame->graph;
        auto& scene = frame->BeginSceneGraph();
        auto hdrImg = g.importTexture(hdrTex, Format::RGBA16F, { halfW, halfH, 1 }, false);

        DepthVisPush dpc{};
        dpc.hdrScale = 2.0f; // Produces values > 1.0 (1.5, 2.0, 3.0) in RGBA16F!
        Command rayCmd{ .op = Op::Dispatch, .pipeline = fx.depthVisPipe, .constantSize = sizeof(dpc) };
        std::memcpy(rayCmd.constants.data(), &dpc, sizeof(dpc));
        auto ray = g.add("HDR DepthVis compute", rayCmd);
        g.read(ray, scene.depth, Access::Sample, Stage::Compute);
        hdrImg = g.write(ray, hdrImg, Access::StorageWrite, Load::Discard, Stage::Compute);
        g.patch(ray, scene.depth, Binding::SampledIndex, offsetof(DepthVisPush, depthIndex), Stage::Compute);
        g.patch(ray, hdrImg, Binding::StorageIndex, offsetof(DepthVisPush, outputIndex), Stage::Compute);
        g.patch(ray, hdrImg, Binding::Width, offsetof(DepthVisPush, outWidth), Stage::Compute);
        g.patch(ray, hdrImg, Binding::Height, offsetof(DepthVisPush, outHeight), Stage::Compute);
        g.dispatchCovering(ray, hdrImg, { 8, 8, 1 });
        g.exportImage(hdrImg);

        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
        CHECK(ri.GetRenderGraphStats().fallbackCount == 0);

        std::vector<uint8_t> bytes;
        REQUIRE(ri.ReadbackTexture(hdrTex, bytes));
        REQUIRE(bytes.size() == size_t(halfW) * halfH * 8u);

        const auto nearF = SampleHalfImage(bytes, halfW, halfW / 4, halfH / 2);
        const auto farF  = SampleHalfImage(bytes, halfW, (halfW * 3) / 4, halfH / 2);
        const auto bgF   = SampleHalfImage(bytes, halfW, halfW / 2, halfH / 2);

        CHECK(nearF.r == doctest::Approx(0.5f).epsilon(0.05));
        CHECK(nearF.g == doctest::Approx(1.5f).epsilon(0.05)); // HDR > 1.0!
        CHECK(nearF.b == doctest::Approx(3.0f).epsilon(0.05)); // HDR > 1.0!

        CHECK(farF.r == doctest::Approx(1.5f).epsilon(0.05));  // HDR > 1.0!
        CHECK(farF.g == doctest::Approx(0.5f).epsilon(0.05));
        CHECK(farF.b == doctest::Approx(3.0f).epsilon(0.05));  // HDR > 1.0!

        CHECK(bgF.r == doctest::Approx(2.0f).epsilon(0.05));   // HDR > 1.0!
        CHECK(bgF.g == doctest::Approx(0.0f).epsilon(0.05));
        CHECK(bgF.b == doctest::Approx(0.0f).epsilon(0.05));

        ri.DestroyTexture(hdrTex);
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT + 1; ++i) fx.SubmitEmpty();
        Renderer::Get().WaitIdle();
    }
}

TEST_CASE("Vulkan RenderGraph - fragment-only depth sampling with depth test and chained compute")
{
    RgTestFixture fx(128, 96, "RGFragAndChainTest");
    auto& ri = RenderInterface::Get();

    // 1. Fragment-only depth sampling + hardware depth test (NO compute dispatch).
    {
        ri.ArmFrameCapture();
        FrameData* frame = fx.BeginWithScene();
        auto& g = frame->graph;
        auto& scene = frame->BeginSceneGraph();

        Command fragCmd{ .op = Op::FullscreenTriangle, .pipeline = fx.fragDepthPipe, .constantSize = sizeof(FragDepthPush) };
        auto pass = g.add("FragDepthSample", fragCmd);
        g.read(pass, scene.depth, Access::Sample, Stage::Fragment);
        g.read(pass, scene.depth, Access::DepthRead);
        g.patch(pass, scene.depth, Binding::SampledIndex, offsetof(FragDepthPush, depthIndex), Stage::Fragment);
        scene.color = g.write(pass, scene.color, Access::Color, Load::Preserve);

        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();

        const auto stats = ri.GetRenderGraphStats();
        CHECK(stats.lastScopeCount == 2);
        CHECK(stats.lastTransientBytes == 0);
        CHECK(stats.fallbackCount == 0);

        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        REQUIRE(ri.ReadCapturedFrame(rgba, w, h));

        const auto nearPx = SampleCaptured(rgba, w, w / 4, h / 2);
        const auto farPx  = SampleCaptured(rgba, w, (w * 3) / 4, h / 2);
        const auto bgPx   = SampleCaptured(rgba, w, w / 2, h / 2);
        // Near quad (z=0.25) rejected z=0.5 fullscreen triangle -> stays blue
        CHECK(nearPx.b > nearPx.r + 80);
        // Far quad (z=0.75) passed z=0.5 test -> yellow (R and G high, B near 0)
        CHECK(farPx.r > 150);
        CHECK(farPx.g > 150);
        CHECK(farPx.b < 20);
        // Background (z=1.0) passed -> magenta (R and B high, G low)
        CHECK(bgPx.r > 180);
        CHECK(bgPx.b > 180);
        CHECK(bgPx.g < 100);
    }

    // 2. Chained compute: Compute1 writes storage A -> Compute2 samples A (binding 0) & writes storage B -> Composite B
    {
        ri.ArmFrameCapture();
        FrameData* frame = fx.BeginWithScene();
        auto& g = frame->graph;
        auto& scene = frame->BeginSceneGraph();

        auto tmpA = g.image("ChainA", { .format = Format::RGBA16F, .extent = { .divisor = 2 } });
        auto tmpB = g.image("ChainB", { .format = Format::RGBA16F, .extent = { .divisor = 2 } });

        DepthVisPush dpc{};
        dpc.hdrScale = 1.0f;
        Command c1Cmd{ .op = Op::Dispatch, .pipeline = fx.depthVisPipe, .constantSize = sizeof(dpc) };
        std::memcpy(c1Cmd.constants.data(), &dpc, sizeof(dpc));
        auto c1 = g.add("Chain step 1", c1Cmd);
        g.read(c1, scene.depth, Access::Sample, Stage::Compute);
        tmpA = g.write(c1, tmpA, Access::StorageWrite, Load::Discard, Stage::Compute);
        g.patch(c1, scene.depth, Binding::SampledIndex, offsetof(DepthVisPush, depthIndex), Stage::Compute);
        g.patch(c1, tmpA, Binding::StorageIndex, offsetof(DepthVisPush, outputIndex), Stage::Compute);
        g.patch(c1, tmpA, Binding::Width, offsetof(DepthVisPush, outWidth), Stage::Compute);
        g.patch(c1, tmpA, Binding::Height, offsetof(DepthVisPush, outHeight), Stage::Compute);
        g.dispatchCovering(c1, tmpA, { 8, 8, 1 });

        Command c2Cmd{ .op = Op::Dispatch, .pipeline = fx.chainPipe, .constantSize = sizeof(ChainPush) };
        auto c2 = g.add("Chain step 2", c2Cmd);
        g.read(c2, tmpA, Access::Sample, Stage::Compute);
        tmpB = g.write(c2, tmpB, Access::StorageWrite, Load::Discard, Stage::Compute);
        g.patch(c2, tmpA, Binding::SampledIndex, offsetof(ChainPush, inputIndex), Stage::Compute);
        g.patch(c2, tmpB, Binding::StorageIndex, offsetof(ChainPush, outputIndex), Stage::Compute);
        g.patch(c2, tmpB, Binding::Width, offsetof(ChainPush, outWidth), Stage::Compute);
        g.patch(c2, tmpB, Binding::Height, offsetof(ChainPush, outHeight), Stage::Compute);
        g.dispatchCovering(c2, tmpB, { 8, 8, 1 });

        CompositePush cpc{};
        cpc.samplerIndex = static_cast<uint32_t>(SamplerId::LinearClamp);
        cpc.alpha = 1.0f;
        cpc.exposure = 1.0f;
        Command blendCmd{ .op = Op::FullscreenTriangle, .pipeline = fx.compositePipe, .constantSize = sizeof(cpc) };
        std::memcpy(blendCmd.constants.data(), &cpc, sizeof(cpc));
        auto blend = g.add("Chain composite", blendCmd);
        g.read(blend, tmpB, Access::Sample, Stage::Fragment);
        g.read(blend, scene.depth, Access::DepthRead);
        g.patch(blend, tmpB, Binding::SampledIndex, offsetof(CompositePush, inputIndex), Stage::Fragment);
        scene.color = g.write(blend, scene.color, Access::Color, Load::Preserve);

        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();

        const auto stats = ri.GetRenderGraphStats();
        CHECK(stats.lastScopeCount == 2);
        CHECK(stats.fallbackCount == 0);

        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        REQUIRE(ri.ReadCapturedFrame(rgba, w, h));
        CHECK(stats.lastTransientBytes == 2ull * ((w + 1) / 2) * ((h + 1) / 2) * 8ull);

        // Chain step 2 swapped R and G: near quad (was G>R) is now R>G; bg (was R>G) is now G>R!
        const auto nearPx = SampleCaptured(rgba, w, w / 4, h / 2);
        const auto bgPx   = SampleCaptured(rgba, w, w / 2, h / 2);
        CHECK(nearPx.r > nearPx.g + 40);
        CHECK(bgPx.g > 200);
        CHECK(bgPx.r < 10);
    }
}

TEST_CASE("Vulkan RenderGraph - Milestone 5 extensibility: two depth effects, artistic order and culling")
{
    RgTestFixture fx(128, 96, "RGExtensibilityTest");
    auto& ri = RenderInterface::Get();

    std::vector<uint8_t> captureAB, captureBA;
    uint32_t w = 0, h = 0;

    // Composition A: Effect 1 (DepthVis, warm tint) -> Effect 2 (DepthOutline, cool tint)
    {
        ri.ArmFrameCapture();
        FrameData* frame = fx.BeginWithScene();
        auto& scene = frame->BeginSceneGraph();
        scene.color = fx.AddDepthVis(frame->graph, scene.color, scene.depth,
                                     1.0f, 0.7f, 1.0f, { 1.0f, 0.2f, 0.1f, 1.0f });
        scene.color = fx.AddDepthOutline(frame->graph, scene.color, scene.depth,
                                         0.7f, { 0.1f, 0.9f, 1.0f, 1.0f });
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();

        const auto stats = ri.GetRenderGraphStats();
        // Both compute passes run between Scope A and Scope B; both blends merge into ONE Scope B!
        CHECK(stats.lastScopeCount == 2);
        CHECK(stats.fallbackCount == 0);
        REQUIRE(ri.ReadCapturedFrame(captureAB, w, h));
        CHECK(stats.lastTransientBytes == 2ull * ((w + 1) / 2) * ((h + 1) / 2) * 8ull);
    }

    // Composition B: Reversed artistic order — Effect 2 -> Effect 1
    {
        ri.ArmFrameCapture();
        FrameData* frame = fx.BeginWithScene();
        auto& scene = frame->BeginSceneGraph();
        scene.color = fx.AddDepthOutline(frame->graph, scene.color, scene.depth,
                                         0.7f, { 0.1f, 0.9f, 1.0f, 1.0f });
        scene.color = fx.AddDepthVis(frame->graph, scene.color, scene.depth,
                                     1.0f, 0.7f, 1.0f, { 1.0f, 0.2f, 0.1f, 1.0f });
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();

        const auto stats = ri.GetRenderGraphStats();
        CHECK(stats.lastScopeCount == 2);
        CHECK(stats.fallbackCount == 0);
        REQUIRE(ri.ReadCapturedFrame(captureBA, w, h));
        CHECK(captureAB != captureBA);

        // Over near quad: AB has cool outline on top (higher B), BA has warm depthVis on top (higher R)
        const auto pxAB = SampleCaptured(captureAB, w, w / 4, h / 2);
        const auto pxBA = SampleCaptured(captureBA, w, w / 4, h / 2);
        CHECK(pxAB.b > pxBA.b + 20);
    }

    // Composition C: Removing Effect 2's consumer eliminates its compute work AND transient allocation!
    {
        FrameData* frame = fx.BeginWithScene();
        auto& scene = frame->BeginSceneGraph();
        scene.color = fx.AddDepthVis(frame->graph, scene.color, scene.depth,
                                     1.0f, 0.7f, 1.0f, { 1.0f, 0.2f, 0.1f, 1.0f }, true);
        scene.color = fx.AddDepthOutline(frame->graph, scene.color, scene.depth,
                                         0.7f, { 0.1f, 0.9f, 1.0f, 1.0f }, /*attachComposite=*/false);
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();

        const auto stats = ri.GetRenderGraphStats();
        CHECK(stats.lastScopeCount == 2);
        CHECK(stats.lastTransientBytes == 1ull * ((w + 1) / 2) * ((h + 1) / 2) * 8ull);
        CHECK(stats.fallbackCount == 0);
    }
}

TEST_CASE("Vulkan RenderGraph - split/default alternation, resize, fallback recovery, history and CPU timing")
{
    RgTestFixture fx(128, 96, "RGLifetimeAndHistoryTest");
    auto& ri = RenderInterface::Get();

    // 1. Alternate split and default frames across multiple in-flight cycles.
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT * 3; ++i)
    {
        FrameData* frame = fx.BeginWithScene();
        if ((i & 1u) == 0u)
        {
            auto& scene = frame->BeginSceneGraph();
            scene.color = fx.AddDepthVis(frame->graph, scene.color, scene.depth,
                                         1.0f, 0.8f, 1.0f, { 1.0f, 1.0f, 1.0f, 1.0f });
        }
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
        const auto stats = ri.GetRenderGraphStats();
        CHECK(stats.lastScopeCount == ((i & 1u) == 0u ? 2u : 1u));
        CHECK(stats.fallbackCount == 0);
    }

    // 2. Surface resize triggers swapchain + depth recreation and re-publishes depth descriptor cleanly.
    {
        Renderer::Get().OnRenderSurfaceResize();
        ri.ArmFrameCapture();
        FrameData* frame = fx.BeginWithScene();
        auto& scene = frame->BeginSceneGraph();
        scene.color = fx.AddDepthVis(frame->graph, scene.color, scene.depth,
                                     1.0f, 1.0f, 1.0f, { 1.0f, 1.0f, 1.0f, 1.0f });
        Renderer::Get().SubmitFrame(frame);
        // Pump a second frame in case the first BeginFrame recreated the swapchain and skipped.
        ri.ArmFrameCapture();
        FrameData* frame2 = fx.BeginWithScene();
        auto& scene2 = frame2->BeginSceneGraph();
        scene2.color = fx.AddDepthVis(frame2->graph, scene2.color, scene2.depth,
                                      1.0f, 1.0f, 1.0f, { 1.0f, 1.0f, 1.0f, 1.0f });
        Renderer::Get().SubmitFrame(frame2);
        Renderer::Get().WaitIdle();

        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        REQUIRE(ri.ReadCapturedFrame(rgba, w, h));
        const auto bgPx = SampleCaptured(rgba, w, w / 2, h / 2);
        CHECK(bgPx.r > 200);
        CHECK(bgPx.g < 10);
    }

    // 3. Read-only depth-writing pipeline rejection -> safe fallback without stranding fence!
    {
        const uint64_t beforeFallbacks = ri.GetRenderGraphStats().fallbackCount;
        FrameData* frame = fx.BeginWithScene();
        auto& g = frame->graph;
        auto& scene = frame->BeginSceneGraph();
        auto mask = g.image("Mask", { .format = Format::RGBA16F, .extent = { .divisor = 2 } });
        DepthVisPush dpc{ .hdrScale = 1.0f };
        Command rayCmd{ .op = Op::Dispatch, .pipeline = fx.depthVisPipe, .constantSize = sizeof(dpc) };
        std::memcpy(rayCmd.constants.data(), &dpc, sizeof(dpc));
        auto ray = g.add("Ray", rayCmd);
        g.read(ray, scene.depth, Access::Sample, Stage::Compute);
        mask = g.write(ray, mask, Access::StorageWrite, Load::Discard, Stage::Compute);
        g.patch(ray, scene.depth, Binding::SampledIndex, offsetof(DepthVisPush, depthIndex), Stage::Compute);
        g.patch(ray, mask, Binding::StorageIndex, offsetof(DepthVisPush, outputIndex), Stage::Compute);
        g.patch(ray, mask, Binding::Width, offsetof(DepthVisPush, outWidth), Stage::Compute);
        g.patch(ray, mask, Binding::Height, offsetof(DepthVisPush, outHeight), Stage::Compute);
        g.dispatchCovering(ray, mask, { 8, 8, 1 });

        CompositePush cpc{ .samplerIndex = 0, .alpha = 1.0f, .exposure = 1.0f, .tint = { 1, 1, 1, 1 } };
        Command badCmd{ .op = Op::FullscreenTriangle, .pipeline = fx.badDepthWriteCompositePipe, .constantSize = sizeof(cpc) };
        std::memcpy(badCmd.constants.data(), &cpc, sizeof(cpc));
        auto bad = g.add("InvalidDepthWriteInReadOnlyScope", badCmd);
        g.read(bad, mask, Access::Sample, Stage::Fragment);
        g.read(bad, scene.depth, Access::DepthRead);
        g.patch(bad, mask, Binding::SampledIndex, offsetof(CompositePush, inputIndex), Stage::Fragment);
        scene.color = g.write(bad, scene.color, Access::Color, Load::Preserve);

        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
        CHECK(ri.GetRenderGraphStats().fallbackCount == beforeFallbacks + 1);

        // Next valid frame succeeds cleanly (fence not stranded).
        ri.ArmFrameCapture();
        FrameData* recovery = fx.BeginWithScene();
        Renderer::Get().SubmitFrame(recovery);
        Renderer::Get().WaitIdle();
        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        REQUIRE(ri.ReadCapturedFrame(rgba, w, h));
        CHECK(SampleCaptured(rgba, w, w / 4, h / 2).b > 150);
    }

    // 4. Temporal history ping-pong import/export + explicit reset path.
    {
        const uint32_t hw = 32, hh = 24;
        ImageDesc desc = ImageDesc::StorageTarget(hw, hh, PixelFormat::RGBA16_Float);
        desc.usage = desc.usage | ImageUsage::CopySrc;
        TextureHandle hist[2] = { ri.CreateTexture(desc), ri.CreateTexture(desc) };
        REQUIRE(hist[0].IsValid());
        REQUIRE(hist[1].IsValid());
        fx.SubmitEmpty();
        Renderer::Get().WaitIdle();
        REQUIRE(ri.IsReady(hist[0]));
        REQUIRE(ri.IsReady(hist[1]));

        auto runHistoryFrame = [&](uint32_t prevIdx, uint32_t nextIdx, bool hasHistory, float injectValue) -> RgbaF32 {
            FrameData* frame = fx.BeginWithScene();
            auto& g = frame->graph;
            auto& scene = frame->BeginSceneGraph();
            HistoryPush hpc{};
            hpc.hasHistory = hasHistory ? 1u : 0u;
            hpc.injectValue = injectValue;
            Command cmd{ .op = Op::Dispatch, .pipeline = fx.historyPipe, .constantSize = sizeof(hpc) };
            std::memcpy(cmd.constants.data(), &hpc, sizeof(hpc));
            auto pass = g.add("TemporalHistory", cmd);
            g.read(pass, scene.depth, Access::Sample, Stage::Compute);
            g.patch(pass, scene.depth, Binding::SampledIndex, offsetof(HistoryPush, depthIndex), Stage::Compute);
            if (hasHistory)
            {
                auto prev = g.importTexture(hist[prevIdx], Format::RGBA16F, { hw, hh, 1 }, true);
                g.read(pass, prev, Access::Sample, Stage::Compute);
                g.patch(pass, prev, Binding::SampledIndex, offsetof(HistoryPush, prevHistoryIndex), Stage::Compute);
            }
            auto next = g.importTexture(hist[nextIdx], Format::RGBA16F, { hw, hh, 1 }, false);
            next = g.write(pass, next, Access::StorageWrite, Load::Discard, Stage::Compute);
            g.patch(pass, next, Binding::StorageIndex, offsetof(HistoryPush, nextHistoryIndex), Stage::Compute);
            g.patch(pass, next, Binding::Width, offsetof(HistoryPush, outWidth), Stage::Compute);
            g.patch(pass, next, Binding::Height, offsetof(HistoryPush, outHeight), Stage::Compute);
            g.dispatchCovering(pass, next, { 8, 8, 1 });
            g.exportImage(next);

            Renderer::Get().SubmitFrame(frame);
            Renderer::Get().WaitIdle();

            std::vector<uint8_t> bytes;
            REQUIRE(ri.ReadbackTexture(hist[nextIdx], bytes));
            return SampleHalfImage(bytes, hw, hw / 4, hh / 2);
        };

        // Frame 0: first frame (no history) -> inject 2.0
        const auto f0 = runHistoryFrame(1, 0, false, 2.0f);
        CHECK(f0.r == doctest::Approx(2.0f).epsilon(0.05));
        CHECK(f0.g == doctest::Approx(0.25f).epsilon(0.05));

        // Frame 1: blends 0.5 * 2.0 + 0.5 * 0.0 = 1.0
        const auto f1 = runHistoryFrame(0, 1, true, 0.0f);
        CHECK(f1.r == doctest::Approx(1.0f).epsilon(0.05));

        // Frame 2: blends 0.5 * 1.0 + 0.5 * 0.0 = 0.5
        const auto f2 = runHistoryFrame(1, 0, true, 0.0f);
        CHECK(f2.r == doctest::Approx(0.5f).epsilon(0.05));

        // Frame 3: explicit history reset -> inject 4.0 (ignores prior 0.5)
        const auto f3 = runHistoryFrame(0, 1, false, 4.0f);
        CHECK(f3.r == doctest::Approx(4.0f).epsilon(0.05));

        ri.DestroyTexture(hist[0]);
        ri.DestroyTexture(hist[1]);
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT + 1; ++i) fx.SubmitEmpty();
        Renderer::Get().WaitIdle();
    }

    // 5. CPU graph build + compile performance sanity check (< 0.5 ms per compile).
    {
        FrameData scratch;
        constexpr int kIterations = 500;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kIterations; ++i)
        {
            scratch.Clear();
            auto& scene = scratch.BeginSceneGraph();
            scene.color = fx.AddDepthVis(scratch.graph, scene.color, scene.depth,
                                         1.0f, 0.7f, 1.0f, { 1, 1, 1, 1 });
            scene.color = fx.AddDepthOutline(scratch.graph, scene.color, scene.depth,
                                             0.7f, { 1, 1, 1, 1 });
            scratch.graph.present(scene.color);
            auto plan = scratch.graph.compile(1920, 1080);
            REQUIRE(bool(plan));
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double avgMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / kIterations;
        CHECK(avgMs < 0.5);
    }
}

TEST_CASE("Vulkan RenderGraph - depth-only DepthPrepass executes before Opaque Equal test")
{
    RgTestFixture fx(128, 96, "RGDepthPrepass");
    auto& ri = RenderInterface::Get();

    GraphicsPipelineDesc prepassDesc{};
    prepassDesc.debugName = "RgTestDepthOnlyPrepass";
    prepassDesc.shaders.vertex.spvData = kRgSceneVert;
    prepassDesc.shaders.vertex.spvSize = sizeof(kRgSceneVert);
    prepassDesc.rasterizerState.cullMode = CullMode::None;
    prepassDesc.depthStencilState.depthTestEnable = true;
    prepassDesc.depthStencilState.depthWriteEnable = true;
    prepassDesc.depthStencilState.depthCompareOp = CompareOp::Less;
    prepassDesc.blendState.attachmentCount = 0;
    prepassDesc.renderTargetLayout.colorCount = 0;
    prepassDesc.renderTargetLayout.depthStencilFormat = PixelFormat::D32_Float;
    const PipelineHandle prepassPipe = ri.CreateGraphicsPipeline(prepassDesc);

    GraphicsPipelineDesc equalDesc{};
    equalDesc.debugName = "RgTestOpaqueDepthEqual";
    equalDesc.shaders.vertex.spvData = kRgSceneVert;
    equalDesc.shaders.vertex.spvSize = sizeof(kRgSceneVert);
    equalDesc.shaders.fragment.spvData = kRgSceneFrag;
    equalDesc.shaders.fragment.spvSize = sizeof(kRgSceneFrag);
    equalDesc.rasterizerState.cullMode = CullMode::None;
    equalDesc.depthStencilState.depthTestEnable = true;
    equalDesc.depthStencilState.depthWriteEnable = false;
    equalDesc.depthStencilState.depthCompareOp = CompareOp::Equal;
    equalDesc.renderTargetLayout.colorCount = 1;
    equalDesc.renderTargetLayout.colorFormats[0] = PixelFormat::BGRA8_UNorm_sRGB;
    equalDesc.renderTargetLayout.depthStencilFormat = PixelFormat::D32_Float;
    const PipelineHandle equalPipe = ri.CreateGraphicsPipeline(equalDesc);

    fx.SubmitEmpty();
    Renderer::Get().WaitIdle();
    REQUIRE(ri.IsReady(prepassPipe));
    REQUIRE(ri.IsReady(equalPipe));

    const uint64_t fallbackBefore = ri.GetRenderGraphStats().fallbackCount;

    ri.ArmFrameCapture();
    Renderer::Get().RequestFrame();
    FrameData* frame = SceneManager::Get().BuildFrame(fx.frameIndex++, 0.016f);

    RHI::DrawPacket prePacket{};
    prePacket.sortKey = RHI::CreateSortKey(RHI::RenderPass::DepthPrepass, 0, prepassPipe.GetIndex(), 0, 0.0f);
    prePacket.geometryId = 0xFFu;
    prePacket.cmdType = static_cast<uint8_t>(RHI::DrawCmdType::Arrays);
    prePacket.arrays.vertexCount = 12;
    prePacket.arrays.firstVertex = 0;

    RHI::DrawPacket opaquePacket{};
    opaquePacket.sortKey = RHI::CreateSortKey(RHI::RenderPass::Opaque, 0, equalPipe.GetIndex(), 0, 0.0f);
    opaquePacket.geometryId = 0xFFu;
    opaquePacket.cmdType = static_cast<uint8_t>(RHI::DrawCmdType::Arrays);
    opaquePacket.arrays.vertexCount = 12;
    opaquePacket.arrays.firstVertex = 0;

    frame->drawPackets.push_back(prePacket);
    frame->drawPackets.push_back(opaquePacket);

    auto& g = frame->graph;
    auto color = g.image("Backbuffer", { .source = Source::Swapchain, .format = Format::Surface });
    auto depth = g.image("Scene depth", { .source = Source::SceneDepth, .format = Format::Depth32 });

    auto prepass = g.add("DepthPrepass", {
        .op = Op::DrawList,
        .first = RHI::RenderPass::DepthPrepass,
        .last = RHI::RenderPass::DepthPrepass
    });
    depth = g.write(prepass, depth, Access::DepthWrite, Load::Clear);

    auto opaque = g.add("Opaque", {
        .op = Op::DrawList,
        .first = RHI::RenderPass::Opaque,
        .last = RHI::RenderPass::Sky
    });
    color = g.write(opaque, color, Access::Color, Load::Clear);
    g.read(opaque, depth, Access::DepthRead);
    frame->sceneGraph = { opaque, color, depth };

    Renderer::Get().SubmitFrame(frame);
    Renderer::Get().WaitIdle();

    const auto rgStats = ri.GetRenderGraphStats();
    CHECK(rgStats.fallbackCount == fallbackBefore);
    CHECK(rgStats.lastScopeCount == 2u);

    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    REQUIRE(ri.ReadCapturedFrame(rgba, w, h));
    REQUIRE(w > 0);
    REQUIRE(h > 0);

    // Quad 0 (left) is blue at z=0.25, Quad 1 (right) is green at z=0.75, center is sky clear.
    const auto left = SampleCaptured(rgba, w, w / 4, h / 2);
    const auto right = SampleCaptured(rgba, w, (w * 3) / 4, h / 2);
    const auto center = SampleCaptured(rgba, w, w / 2, h / 2);
    CHECK(left.b > left.g);
    CHECK(left.b > 180);
    CHECK(right.g > right.b);
    CHECK(right.g > 180);
    CHECK(center.b > center.g);
    CHECK(center.r > left.r + 30);

    ri.DestroyPipeline(prepassPipe);
    ri.DestroyPipeline(equalPipe);
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT + 1; ++i)
        fx.SubmitEmpty();
    Renderer::Get().WaitIdle();
}

TEST_CASE("RenderGraph - R11G11B10_Float format and bpp")
{
    CHECK(Zero::PixelFormat::R11G11B10_Float == Zero::PixelFormat::RG11B10_Float);

    const Zero::ImageDesc desc = Zero::ImageDesc::ColorTarget(2, 2, Zero::PixelFormat::R11G11B10_Float);
    CHECK_FALSE(desc.isDepthFormat());
    CHECK_FALSE(desc.hasStencil());

    Zero::RG::Graph g;
    auto hdr = g.image("R11G11B10F_HDR", { .format = Zero::RG::Format::R11G11B10F, .extent = { 4, 4, 1 } });
    auto pass = g.add("WriteR11", { .op = Zero::RG::Op::DrawList });
    hdr = g.write(pass, hdr, Zero::RG::Access::Color, Zero::RG::Load::Clear);
    g.exportImage(hdr);
    const auto plan = g.compile(4, 4);
    REQUIRE_MESSAGE(bool(plan), plan.error);

    auto& ri = Zero::RenderInterface::Get();
    const uint64_t failedBefore = ri.GetTextureResourceStats().failedRequests;
    const auto tex = ri.CreateTexture(desc);
    REQUIRE(tex.IsValid());
    const std::array<uint8_t, 16> pixels{};
    ri.UpdateTexture(tex, { .data = pixels.data(), .dataSize = 15, .width = 2, .height = 2 });
    CHECK(ri.GetTextureResourceStats().failedRequests == failedBefore + 1);
    ri.UpdateTexture(tex, { .data = pixels.data(), .dataSize = 16, .width = 2, .height = 2 });
    CHECK(ri.GetTextureResourceStats().failedRequests == failedBefore + 1);
    ri.DestroyTexture(tex);
}

TEST_CASE("Vulkan RenderGraph - rejects out-of-bounds push constant patch")
{
    RgTestFixture fx(64, 64, "RGPatchBounds");
    auto& ri = RenderInterface::Get();

    struct PatchPass
    {
        FrameData* frame;
        Pass pass;
        Image mask;
    };
    auto beginPass = [&](const char* name, DepthVisPush pc) -> PatchPass {
        auto* frame = fx.BeginWithScene();
        auto scene = frame->BeginSceneGraph();
        auto& g = frame->graph;
        auto mask = g.image("BoundsMask", { .format = Format::RGBA16F, .extent = { 16, 16, 1 } });
        Command cmd{ .op = Op::Dispatch, .pipeline = fx.depthVisPipe, .constantSize = sizeof(pc) };
        std::memcpy(cmd.constants.data(), &pc, sizeof(pc));
        auto pass = g.add(name, cmd);
        g.read(pass, scene.depth, Access::Sample, Stage::Compute);
        mask = g.write(pass, mask, Access::StorageWrite, Load::Discard, Stage::Compute);
        g.patch(pass, scene.depth, Binding::SampledIndex, offsetof(DepthVisPush, depthIndex), Stage::Compute);
        g.patch(pass, mask, Binding::StorageIndex, offsetof(DepthVisPush, outputIndex), Stage::Compute);
        g.patch(pass, mask, Binding::Width, offsetof(DepthVisPush, outWidth), Stage::Compute);
        g.patch(pass, mask, Binding::Height, offsetof(DepthVisPush, outHeight), Stage::Compute);
        g.dispatchCovering(pass, mask, { 8, 8, 1 });
        g.exportImage(mask);
        return { frame, pass, mask };
    };

    SUBCASE("32-bit binding patch past constantSize")
    {
        const uint64_t fallbacksBefore = ri.GetRenderGraphStats().fallbackCount;
        auto [frame, pass, mask] = beginPass("BadPatch32", {});
        frame->graph.patch(pass, mask, Binding::StorageIndex, sizeof(DepthVisPush), Stage::Compute);
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
        CHECK(ri.GetRenderGraphStats().fallbackCount > fallbacksBefore);
    }

    SUBCASE("64-bit address patch straddling constantSize")
    {
        const auto bufDesc = BufferDesc::Storage(64, "PatchBoundsBuf");
        auto buf = ri.CreateBuffer(bufDesc);
        fx.SubmitEmpty();
        Renderer::Get().WaitIdle();
        REQUIRE(ri.IsReady(buf));

        const uint64_t fallbacksBefore = ri.GetRenderGraphStats().fallbackCount;
        auto [frame, pass, mask] = beginPass("BadPatch64", {});
        auto bufRes = frame->graph.importBuffer(buf, 64, true);
        frame->graph.read(pass, bufRes, Access::StorageRead, Stage::Compute);
        frame->graph.patch(pass, bufRes, Binding::Address, sizeof(DepthVisPush) - 4u, Stage::Compute);
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
        CHECK(ri.GetRenderGraphStats().fallbackCount > fallbacksBefore);
        ri.DestroyBuffer(buf);
    }

    SUBCASE("patch offset past Command constants capacity")
    {
        const uint64_t fallbacksBefore = ri.GetRenderGraphStats().fallbackCount;
        auto [frame, pass, mask] = beginPass("BadPatchPastCapacity", {});
        frame->graph.patch(pass, mask, Binding::StorageIndex, 256u, Stage::Compute);
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
        CHECK(ri.GetRenderGraphStats().fallbackCount > fallbacksBefore);
    }

    SUBCASE("64-bit address patch on image resource")
    {
        const uint64_t fallbacksBefore = ri.GetRenderGraphStats().fallbackCount;
        auto [frame, pass, mask] = beginPass("BadPatchAddrOnImage", {});
        frame->graph.patch(pass, mask, Binding::Address, static_cast<uint32_t>(offsetof(DepthVisPush, pad)) + 4u, Stage::Compute);
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
        CHECK(ri.GetRenderGraphStats().fallbackCount > fallbacksBefore);
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT + 1; ++i)
        fx.SubmitEmpty();
    Renderer::Get().WaitIdle();
}

TEST_CASE("Vulkan RenderGraph - reverse-Z depth clear and CompareOp::Greater")
{
    static_assert(ReverseDepthCompareOp(CompareOp::Less) == CompareOp::Greater);
    static_assert(ReverseDepthCompareOp(CompareOp::Greater) == CompareOp::Less);
    static_assert(ReverseDepthCompareOp(CompareOp::LessEqual) == CompareOp::GreaterEqual);
    static_assert(ReverseDepthCompareOp(CompareOp::GreaterEqual) == CompareOp::LessEqual);
    static_assert(ReverseDepthCompareOp(CompareOp::Equal) == CompareOp::Equal);
    static_assert(ReverseDepthCompareOp(CompareOp::Never) == CompareOp::Never);
    static_assert(ReverseDepthCompareOp(CompareOp::Always) == CompareOp::Always);
    static_assert(DepthStencilState::Default().depthCompareOp == CompareOp::Less);
    static_assert(DepthStencilState::DefaultReverseZ().depthCompareOp == CompareOp::Greater);
    static_assert(DepthStencilState::DefaultReverseZ().depthWriteEnable == true);
    static_assert(DepthStencilState::ReadOnlyReverseZ().depthCompareOp == CompareOp::Greater);
    static_assert(DepthStencilState::ReadOnlyReverseZ().depthWriteEnable == false);
    static_assert(RasterizerState::ShadowMapReverseZ().depthBiasConstant == -RasterizerState::ShadowMap().depthBiasConstant);
    static_assert(RasterizerState::ShadowMapReverseZ().depthBiasSlopeFactor == -RasterizerState::ShadowMap().depthBiasSlopeFactor);

    RgTestFixture fx(64, 64, "RGReverseZ");
    auto& ri = RenderInterface::Get();

    GraphicsPipelineDesc desc{};
    desc.debugName = "RgTestReverseZ";
    desc.shaders.vertex.spvData = kRgSceneVert;
    desc.shaders.vertex.spvSize = sizeof(kRgSceneVert);
    desc.shaders.fragment.spvData = kRgSceneFrag;
    desc.shaders.fragment.spvSize = sizeof(kRgSceneFrag);
    desc.rasterizerState.cullMode = CullMode::None;
    desc.depthStencilState = DepthStencilState::DefaultReverseZ();
    desc.renderTargetLayout.colorCount = 1;
    desc.renderTargetLayout.colorFormats[0] = PixelFormat::BGRA8_UNorm_sRGB;
    desc.renderTargetLayout.depthStencilFormat = PixelFormat::D32_Float;
    const PipelineHandle revPipe = ri.CreateGraphicsPipeline(desc);
    fx.SubmitEmpty();
    Renderer::Get().WaitIdle();
    REQUIRE(ri.IsReady(revPipe));

    const auto [fbW, fbH] = fx.window.GetFrameBufferSize();
    const uint32_t halfW = (fbW + 1) / 2;
    const uint32_t halfH = (fbH + 1) / 2;
    ImageDesc hdrDesc = ImageDesc::StorageTarget(halfW, halfH, PixelFormat::RGBA16_Float);
    hdrDesc.usage = hdrDesc.usage | ImageUsage::CopySrc;
    TextureHandle hdrTex = ri.CreateTexture(hdrDesc);
    REQUIRE(hdrTex.IsValid());
    fx.SubmitEmpty();
    Renderer::Get().WaitIdle();
    REQUIRE(ri.IsReady(hdrTex));

    auto submitWithClear = [&](float depthClear) {
        ri.ArmFrameCapture();
        Renderer::Get().RequestFrame();
        FrameData* frame = SceneManager::Get().BuildFrame(fx.frameIndex++, 0.016f);
        frame->depthClear = depthClear;
        RHI::DrawPacket packet{};
        packet.sortKey = RHI::CreateSortKey(RHI::RenderPass::Opaque, 0, revPipe.GetIndex(), 0, 0.0f);
        packet.geometryId = 0xFFu;
        packet.cmdType = static_cast<uint8_t>(RHI::DrawCmdType::Arrays);
        packet.arrays.vertexCount = 12;
        frame->drawPackets.push_back(packet);

        auto& g = frame->graph;
        auto& scene = frame->BeginSceneGraph();
        auto hdrImg = g.importTexture(hdrTex, Format::RGBA16F, { halfW, halfH, 1 }, false);
        DepthVisPush dpc{};
        dpc.hdrScale = 1.0f;
        Command rayCmd{ .op = Op::Dispatch, .pipeline = fx.depthVisPipe, .constantSize = sizeof(dpc) };
        std::memcpy(rayCmd.constants.data(), &dpc, sizeof(dpc));
        auto ray = g.add("ReverseZ DepthVis", rayCmd);
        g.read(ray, scene.depth, Access::Sample, Stage::Compute);
        hdrImg = g.write(ray, hdrImg, Access::StorageWrite, Load::Discard, Stage::Compute);
        g.patch(ray, scene.depth, Binding::SampledIndex, offsetof(DepthVisPush, depthIndex), Stage::Compute);
        g.patch(ray, hdrImg, Binding::StorageIndex, offsetof(DepthVisPush, outputIndex), Stage::Compute);
        g.patch(ray, hdrImg, Binding::Width, offsetof(DepthVisPush, outWidth), Stage::Compute);
        g.patch(ray, hdrImg, Binding::Height, offsetof(DepthVisPush, outHeight), Stage::Compute);
        g.dispatchCovering(ray, hdrImg, { 8, 8, 1 });
        g.exportImage(hdrImg);

        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
        CHECK(ri.GetRenderGraphStats().fallbackCount == 0);
    };

    // Clear = 0.0: both z=0.25 and z=0.75 pass Greater and background depth is 0.0.
    {
        submitWithClear(0.0f);
        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        REQUIRE(ri.ReadCapturedFrame(rgba, w, h));
        const auto leftPx = SampleCaptured(rgba, w, w / 4, h / 2);
        const auto rightPx = SampleCaptured(rgba, w, (w * 3) / 4, h / 2);
        CHECK(leftPx.b > leftPx.g + 80);
        CHECK(rightPx.g > rightPx.b + 80);

        std::vector<uint8_t> bytes;
        REQUIRE(ri.ReadbackTexture(hdrTex, bytes));
        const auto leftD = SampleHalfImage(bytes, halfW, halfW / 4, halfH / 2);
        const auto rightD = SampleHalfImage(bytes, halfW, (halfW * 3) / 4, halfH / 2);
        const auto bgD = SampleHalfImage(bytes, halfW, halfW / 2, halfH / 2);
        CHECK(leftD.r == doctest::Approx(0.25f).epsilon(0.05));
        CHECK(rightD.r == doctest::Approx(0.75f).epsilon(0.05));
        CHECK(bgD.r == doctest::Approx(0.0f).epsilon(0.02));
    }

    // Clear = 1.0 (default): both z=0.25 and z=0.75 fail Greater.
    {
        submitWithClear(1.0f);
        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        REQUIRE(ri.ReadCapturedFrame(rgba, w, h));
        const auto leftPx = SampleCaptured(rgba, w, w / 4, h / 2);
        const auto rightPx = SampleCaptured(rgba, w, (w * 3) / 4, h / 2);
        const auto bgPx = SampleCaptured(rgba, w, w / 2, h / 2);
        CHECK(leftPx.r == bgPx.r);
        CHECK(leftPx.g == bgPx.g);
        CHECK(leftPx.b == bgPx.b);
        CHECK(rightPx.r == bgPx.r);
        CHECK(rightPx.g == bgPx.g);
        CHECK(rightPx.b == bgPx.b);
    }

    ri.DestroyPipeline(revPipe);
    ri.DestroyTexture(hdrTex);
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT + 1; ++i)
        fx.SubmitEmpty();
    Renderer::Get().WaitIdle();
}
