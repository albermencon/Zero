#include <doctest.h>
#include <Engine/Window.h>
#include <Engine/Graphics/RenderInterface.h>
#include <Engine/Graphics/ImageDesc.h>
#include <Engine/Graphics/FrameData.h>
#include <Engine/Scene/SceneManager.h>
#include "Graphics/Renderer/Renderer.h"
#include "Graphics/Renderer/RenderInterfaceImpl.h"
#include "Graphics/core/Texture.h"
#include "Graphics/core/Buffer.h"
#include "Bindless0.spv.h"
#include "Bindless1.spv.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace
{
    using namespace Zero;

    void PumpFrames(uint64_t& frameIndex, uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            Renderer::Get().RequestFrame();
            FrameData* frame = SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
            Renderer::Get().SubmitFrame(frame);
        }
        Renderer::Get().WaitIdle();
    }
}

TEST_CASE("Vulkan - Texture validation rejects unsupported requests")
{
    auto& ri = RenderInterface::Get();
    const uint32_t beforeFailed = ri.GetTextureResourceStats().failedRequests;

    // 0x0 dimensions
    {
        ImageDesc d = ImageDesc::Texture2D(0, 8, PixelFormat::RGBA8_UNorm);
        CHECK(!ri.CreateTexture(d).IsValid());
    }
    // Invalid 3D texture (zero depth)
    {
        ImageDesc d = ImageDesc::Volume(4, 4, 0, PixelFormat::RGBA8_UNorm);
        CHECK(!ri.CreateTexture(d).IsValid());
    }
    // Depth texture
    {
        ImageDesc d = ImageDesc::DepthTarget(8, 8, PixelFormat::D32_Float);
        CHECK(!ri.CreateTexture(d).IsValid());
    }
    // Missing Sampled usage
    {
        ImageDesc d = ImageDesc::Texture2D(8, 8, PixelFormat::RGBA8_UNorm);
        d.usage = ImageUsage::CopyDst;
        CHECK(!ri.CreateTexture(d).IsValid());
    }
    // Unsupported format
    {
        ImageDesc d = ImageDesc::Texture2D(8, 8, PixelFormat::RGBA32_Float);
        CHECK(!ri.CreateTexture(d).IsValid());
    }

    const uint32_t afterFailed = ri.GetTextureResourceStats().failedRequests;
    CHECK(afterFailed == beforeFailed + 5);

    // 0 array layers
    {
        ImageDesc d = ImageDesc::Texture2DArray(8, 8, 0, PixelFormat::RGBA8_UNorm);
        CHECK(!ri.CreateTexture(d).IsValid());
    }
    // Excessive array layers
    {
        ImageDesc d = ImageDesc::Texture2DArray(8, 8, 2049, PixelFormat::RGBA8_UNorm);
        CHECK(!ri.CreateTexture(d).IsValid());
    }
    // Invalid cubemap shapes
    {
        ImageDesc d = ImageDesc::Cubemap(8, PixelFormat::RGBA8_UNorm);
        d.width = 4;
        CHECK(!ri.CreateTexture(d).IsValid());
    }
    {
        ImageDesc d = ImageDesc::Cubemap(8, PixelFormat::RGBA8_UNorm);
        d.arrayLayers = 12;
        CHECK(!ri.CreateTexture(d).IsValid());
    }
    {
        ImageDesc d = ImageDesc::Cubemap(8, PixelFormat::RGBA8_UNorm);
        d.isArray = true;
        CHECK(!ri.CreateTexture(d).IsValid());
    }
    {
        ImageDesc d = ImageDesc::Cubemap(8, PixelFormat::RGBA8_UNorm);
        d.usage = d.usage | ImageUsage::Storage;
        CHECK(!ri.CreateTexture(d).IsValid());
    }

    CHECK(ri.GetTextureResourceStats().failedRequests == afterFailed + 6);
}

TEST_CASE("Vulkan - Cubemap upload, ViewCube metadata, and 6-face readback")
{
    WindowProps props("VulkanCubemapTest", BackendType::Vulkan, 128, 128, false, false, false, false);
    Window window(props);

    Renderer::Get().Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    uint64_t frameIndex = 0;

    auto& ri = RenderInterface::Get();

    constexpr uint32_t FaceSize = 8;
    constexpr uint32_t Faces = 6;
    constexpr size_t FaceBytes = static_cast<size_t>(FaceSize) * FaceSize * 4;

    ImageDesc cubeDesc = ImageDesc::Cubemap(FaceSize, PixelFormat::RGBA8_UNorm);
    cubeDesc.usage = ImageUsage::Sampled | ImageUsage::CopyDst | ImageUsage::CopySrc;
    cubeDesc.debugName = "TestCubemap";

    TextureHandle cube = ri.CreateTexture(cubeDesc);
    REQUIRE(cube.IsValid());

    std::vector<uint8_t> expected(FaceBytes * Faces, 0);
    std::vector<std::vector<uint8_t>> faceInputs(Faces);
    for (uint32_t face = 0; face < Faces; ++face)
    {
        faceInputs[face].resize(FaceBytes);
        for (uint32_t y = 0; y < FaceSize; ++y)
        {
            for (uint32_t x = 0; x < FaceSize; ++x)
            {
                const uint8_t r = static_cast<uint8_t>(20 + face * 35 + x * 4);
                const uint8_t g = static_cast<uint8_t>(10 + face * 30 + y * 6);
                const uint8_t b = static_cast<uint8_t>(200 - face * 28);
                const uint8_t a = 255;

                const size_t fIdx = (static_cast<size_t>(y) * FaceSize + x) * 4;
                faceInputs[face][fIdx + 0] = r;
                faceInputs[face][fIdx + 1] = g;
                faceInputs[face][fIdx + 2] = b;
                faceInputs[face][fIdx + 3] = a;

                const size_t eIdx = face * FaceBytes + fIdx;
                expected[eIdx + 0] = r;
                expected[eIdx + 1] = g;
                expected[eIdx + 2] = b;
                expected[eIdx + 3] = a;
            }
        }

        TextureUpdate upd{};
        upd.data = faceInputs[face].data();
        upd.dataSize = faceInputs[face].size();
        upd.arrayLayer = face;
        upd.width = FaceSize;
        upd.height = FaceSize;
        ri.UpdateTexture(cube, upd);
    }

    PumpFrames(frameIndex, 1);
    REQUIRE(ri.IsReady(cube));
    CHECK(ri.GetStagedTextureUpdateCount(cube) == Faces);
    CHECK(ri.GetTextureBindlessIndex(cube) == cube.GetIndex());

    {
        const Texture* native = RenderInterfaceImpl::Get().textureRegistry.GetBackendResource(cube);
        REQUIRE(native != nullptr);
        CHECK(native->GetArrayLayers() == Faces);
        CHECK(native->GetViewType() == ImageViewType::ViewCube);
        CHECK(native->IsCube());
        CHECK(!native->IsArray());
    }

    std::vector<uint8_t> readback;
    REQUIRE(ri.ReadbackTexture(cube, readback));
    REQUIRE(readback.size() == expected.size());
    CHECK(std::memcmp(readback.data(), expected.data(), expected.size()) == 0);

    ri.DestroyTexture(cube);
    PumpFrames(frameIndex, 2 * MAX_FRAMES_IN_FLIGHT + 1);

    Renderer::Get().WaitIdle();
    Renderer::Get().Shutdown();
    SceneManager::Get().Shutdown();

    const TextureResourceStats finalStats = ri.GetTextureResourceStats();
    CHECK(finalStats.liveNativeTextures == 0);
    CHECK(finalStats.retiredPendingFence == 0);
    CHECK(finalStats.pendingTextures == 0);
}

TEST_CASE("Vulkan - Asymmetric checkerboard upload, offset update, readback, cancellation, stale gen, and shutdown")
{
    WindowProps props("VulkanTextureTest", BackendType::Vulkan, 128, 128, false, false, false, false);
    Window window(props);

    Renderer::Get().Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    uint64_t frameIndex = 0;

    auto& ri = RenderInterface::Get();

    // 1. Asymmetric 8x6 checkerboard with non-tightly-packed srcRowPitch (48 bytes vs 32 bytes row)
    constexpr uint32_t W = 8;
    constexpr uint32_t H = 6;
    constexpr uint32_t kSrcPitch = 48;

    ImageDesc desc = ImageDesc::Texture2D(W, H, PixelFormat::RGBA8_UNorm);
    desc.usage = ImageUsage::Sampled | ImageUsage::CopyDst | ImageUsage::CopySrc;
    desc.debugName = "TestCheckerboard";

    TextureHandle tex = ri.CreateTexture(desc);
    REQUIRE(tex.IsValid());

    std::vector<uint8_t> expected(W * H * 4, 0);
    std::vector<uint8_t> pitchedInput(H * kSrcPitch, 0xAA);
    for (uint32_t y = 0; y < H; ++y)
    {
        for (uint32_t x = 0; x < W; ++x)
        {
            const bool odd = ((x + y) & 1u) != 0;
            // Asymmetric values encode (x, y) to catch flips/transposes
            const uint8_t r = odd ? static_cast<uint8_t>(20 + x * 25) : 5;
            const uint8_t g = odd ? static_cast<uint8_t>(30 + y * 30) : 10;
            const uint8_t b = (x == 0 && y == 0) ? 255 : (odd ? 180 : 40);
            const uint8_t a = 255;

            const size_t dstIdx = (y * W + x) * 4;
            expected[dstIdx + 0] = r;
            expected[dstIdx + 1] = g;
            expected[dstIdx + 2] = b;
            expected[dstIdx + 3] = a;

            const size_t srcIdx = y * kSrcPitch + x * 4;
            pitchedInput[srcIdx + 0] = r;
            pitchedInput[srcIdx + 1] = g;
            pitchedInput[srcIdx + 2] = b;
            pitchedInput[srcIdx + 3] = a;
        }
    }

    TextureUpdate fullUpd{};
    fullUpd.data = pitchedInput.data();
    fullUpd.dataSize = pitchedInput.size();
    fullUpd.width = W;
    fullUpd.height = H;
    fullUpd.srcRowPitch = kSrcPitch;
    ri.UpdateTexture(tex, fullUpd);

    // Out-of-bounds update must fail safely without corrupting texture
    {
        uint8_t badPixel[4] = { 1, 2, 3, 4 };
        TextureUpdate bad{};
        bad.data = badPixel;
        bad.dataSize = sizeof(badPixel);
        bad.dstX = 7;
        bad.dstY = 5;
        bad.width = 2; // 7 + 2 > 8
        bad.height = 1;
        ri.UpdateTexture(tex, bad);
    }

    PumpFrames(frameIndex, 1);
    CHECK(ri.IsReady(tex));
    CHECK(ri.GetTextureResourceStats().liveNativeTextures == 1);

    // 2. Update an offset 3x2 sub-rectangle at (3, 4) across frames
    constexpr uint32_t subX = 3, subY = 4, subW = 3, subH = 2;
    std::vector<uint8_t> patch(subW * subH * 4);
    for (uint32_t py = 0; py < subH; ++py)
    {
        for (uint32_t px = 0; px < subW; ++px)
        {
            const uint8_t r = 240;
            const uint8_t g = static_cast<uint8_t>(50 + px * 40);
            const uint8_t b = static_cast<uint8_t>(90 + py * 70);
            const uint8_t a = 255;

            const size_t pIdx = (py * subW + px) * 4;
            patch[pIdx + 0] = r;
            patch[pIdx + 1] = g;
            patch[pIdx + 2] = b;
            patch[pIdx + 3] = a;

            const size_t eIdx = ((subY + py) * W + (subX + px)) * 4;
            expected[eIdx + 0] = r;
            expected[eIdx + 1] = g;
            expected[eIdx + 2] = b;
            expected[eIdx + 3] = a;
        }
    }

    TextureUpdate patchUpd{};
    patchUpd.data = patch.data();
    patchUpd.dataSize = patch.size();
    patchUpd.dstX = subX;
    patchUpd.dstY = subY;
    patchUpd.width = subW;
    patchUpd.height = subH;
    ri.UpdateTexture(tex, patchUpd);

    PumpFrames(frameIndex, 1);

    std::vector<uint8_t> readback;
    REQUIRE(ri.ReadbackTexture(tex, readback));
    REQUIRE(readback.size() == expected.size());
    CHECK(std::memcmp(readback.data(), expected.data(), expected.size()) == 0);

    // 3. Create + Update + Destroy in one producer frame -> never resurrects, returns to 1 live texture
    {
        TextureHandle transient = ri.CreateTexture(desc);
        REQUIRE(transient.IsValid());
        ri.UpdateTexture(transient, fullUpd);
        ri.DestroyTexture(transient);
        CHECK(!ri.IsReady(transient));

        PumpFrames(frameIndex, 1);
        CHECK(!ri.IsReady(transient));
        CHECK(ri.GetTextureResourceStats().liveNativeTextures == 1);
        CHECK(ri.GetTextureResourceStats().pendingTextures == 0);
    }

    // 4. Stale generation protection after destroy + slot reuse
    const TextureHandle oldHandle = tex;
    ri.DestroyTexture(oldHandle);
    PumpFrames(frameIndex, 2 * MAX_FRAMES_IN_FLIGHT + 1);
    CHECK(ri.GetTextureResourceStats().liveNativeTextures == 0);
    CHECK(ri.GetTextureResourceStats().retiredPendingFence == 0);

    TextureHandle newHandle = ri.CreateTexture(desc);
    REQUIRE(newHandle.IsValid());
    CHECK(newHandle.GetGeneration() != oldHandle.GetGeneration());
    ri.UpdateTexture(newHandle, fullUpd);
    PumpFrames(frameIndex, 1);
    REQUIRE(ri.IsReady(newHandle));
    CHECK(ri.GetStagedTextureUpdateCount(oldHandle) == 0);
    CHECK(ri.GetStagedTextureUpdateCount(newHandle) == 1);
    CHECK(ri.GetTextureBindlessIndex(oldHandle) == 0);
    CHECK(ri.GetTextureBindlessIndex(newHandle) == newHandle.GetIndex());

    // Stale handle operations must not affect newHandle
    ri.UpdateTexture(oldHandle, patchUpd);
    ri.DestroyTexture(oldHandle);
    PumpFrames(frameIndex, 2);
    CHECK(ri.IsReady(newHandle));
    CHECK(ri.GetTextureResourceStats().liveNativeTextures == 1);

    // 5. Skipped surface (BeginFrame returns false on surface resize) carries pending upload forward and shuts down cleanly
    {
        Renderer::Get().OnRenderSurfaceResize();
        TextureHandle carriedTex = ri.CreateTexture(desc);
        REQUIRE(carriedTex.IsValid());
        ri.UpdateTexture(carriedTex, fullUpd);
        PumpFrames(frameIndex, 2);
        REQUIRE(ri.IsReady(carriedTex));
        std::vector<uint8_t> carriedReadback;
        REQUIRE(ri.ReadbackTexture(carriedTex, carriedReadback));
        CHECK(carriedReadback.size() == W * H * 4);

        ri.DestroyTexture(carriedTex);
        ri.DestroyTexture(newHandle);
        for (int i = 0; i < 2; ++i)
        {
            Renderer::Get().RequestFrame();
            FrameData* f = SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
            Renderer::Get().SubmitFrame(f);
        }
    }

    Renderer::Get().WaitIdle();
    Renderer::Get().Shutdown();
    SceneManager::Get().Shutdown();

    const TextureResourceStats finalStats = ri.GetTextureResourceStats();
    CHECK(finalStats.liveNativeTextures == 0);
    CHECK(finalStats.retiredPendingFence == 0);
    CHECK(finalStats.pendingTextures == 0);
}

TEST_CASE("Vulkan - Texture2DArray multi-layer upload, partial layer update, and readback")
{
    WindowProps props("VulkanTexture2DArrayTest", BackendType::Vulkan, 128, 128, false, false, false, false);
    Window window(props);

    Renderer::Get().Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    uint64_t frameIndex = 0;

    auto& ri = RenderInterface::Get();

    // 1. Single-layer Texture2DArray still produces an e2DArray view
    ImageDesc singleLayerDesc = ImageDesc::Texture2DArray(4, 4, 1, PixelFormat::RGBA8_UNorm);
    singleLayerDesc.debugName = "TestSingleLayerArray";
    TextureHandle singleLayerTex = ri.CreateTexture(singleLayerDesc);
    REQUIRE(singleLayerTex.IsValid());

    // 2. 4-layer 8x6 Texture2DArray
    constexpr uint32_t W = 8;
    constexpr uint32_t H = 6;
    constexpr uint32_t Layers = 4;
    constexpr uint32_t kSrcPitch = 48;
    constexpr size_t LayerBytes = static_cast<size_t>(W) * H * 4;

    ImageDesc arrayDesc = ImageDesc::Texture2DArray(W, H, Layers, PixelFormat::RGBA8_UNorm);
    arrayDesc.usage = ImageUsage::Sampled | ImageUsage::CopyDst | ImageUsage::CopySrc;
    arrayDesc.debugName = "TestTexture2DArray";

    TextureHandle arrayTex = ri.CreateTexture(arrayDesc);
    REQUIRE(arrayTex.IsValid());

    std::vector<uint8_t> expected(LayerBytes * Layers, 0);
    std::vector<std::vector<uint8_t>> layerInputs(Layers);
    for (uint32_t layer = 0; layer < Layers; ++layer)
    {
        const uint32_t pitch = (layer == 2) ? kSrcPitch : (W * 4);
        layerInputs[layer].assign(static_cast<size_t>(H) * pitch, 0xCC);
        for (uint32_t y = 0; y < H; ++y)
        {
            for (uint32_t x = 0; x < W; ++x)
            {
                const uint8_t r = static_cast<uint8_t>(10 + layer * 50 + x * 3);
                const uint8_t g = static_cast<uint8_t>(20 + layer * 40 + y * 5);
                const uint8_t b = static_cast<uint8_t>(30 + ((x + y + layer) & 1u) * 180);
                const uint8_t a = 255;

                const size_t eIdx = layer * LayerBytes + (static_cast<size_t>(y) * W + x) * 4;
                expected[eIdx + 0] = r;
                expected[eIdx + 1] = g;
                expected[eIdx + 2] = b;
                expected[eIdx + 3] = a;

                const size_t sIdx = static_cast<size_t>(y) * pitch + x * 4;
                layerInputs[layer][sIdx + 0] = r;
                layerInputs[layer][sIdx + 1] = g;
                layerInputs[layer][sIdx + 2] = b;
                layerInputs[layer][sIdx + 3] = a;
            }
        }
    }

    // Upload layers in non-sequential order to catch subresource/layout bugs
    const uint32_t uploadOrder[Layers] = { 2, 0, 3, 1 };
    for (uint32_t layer : uploadOrder)
    {
        TextureUpdate upd{};
        upd.data = layerInputs[layer].data();
        upd.dataSize = layerInputs[layer].size();
        upd.arrayLayer = layer;
        upd.width = W;
        upd.height = H;
        upd.srcRowPitch = (layer == 2) ? kSrcPitch : 0;
        ri.UpdateTexture(arrayTex, upd);
    }

    // Out-of-bounds arrayLayer must be rejected cleanly
    const uint32_t beforeBadLayer = ri.GetTextureResourceStats().failedRequests;
    {
        uint8_t badPixel[4] = { 9, 8, 7, 6 };
        TextureUpdate bad{};
        bad.data = badPixel;
        bad.dataSize = sizeof(badPixel);
        bad.arrayLayer = Layers;
        bad.width = 1;
        bad.height = 1;
        ri.UpdateTexture(arrayTex, bad);
    }
    CHECK(ri.GetTextureResourceStats().failedRequests == beforeBadLayer + 1);

    PumpFrames(frameIndex, 1);
    CHECK(ri.GetStagedTextureUpdateCount(singleLayerTex) == 0);
    CHECK(ri.GetStagedTextureUpdateCount(arrayTex) == Layers);
    REQUIRE(ri.IsReady(singleLayerTex));
    REQUIRE(ri.IsReady(arrayTex));

    {
        auto& impl = RenderInterfaceImpl::Get();
        const Texture* singleTex = impl.textureRegistry.GetBackendResource(singleLayerTex);
        REQUIRE(singleTex != nullptr);
        CHECK(singleTex->GetArrayLayers() == 1);
        CHECK(singleTex->GetViewType() == ImageViewType::View2DArray);
        CHECK(singleTex->IsArray());

        const Texture* arrayTexPtr = impl.textureRegistry.GetBackendResource(arrayTex);
        REQUIRE(arrayTexPtr != nullptr);
        CHECK(arrayTexPtr->GetArrayLayers() == Layers);
        CHECK(arrayTexPtr->GetViewType() == ImageViewType::View2DArray);
        CHECK(arrayTexPtr->IsArray());
    }

    // Partial sub-rectangle update on layer 2 across a second frame
    constexpr uint32_t targetLayer = 2;
    constexpr uint32_t subX = 2, subY = 3, subW = 4, subH = 2;
    std::vector<uint8_t> patch(static_cast<size_t>(subW) * subH * 4);
    for (uint32_t py = 0; py < subH; ++py)
    {
        for (uint32_t px = 0; px < subW; ++px)
        {
            const uint8_t r = 250;
            const uint8_t g = static_cast<uint8_t>(10 + px * 55);
            const uint8_t b = static_cast<uint8_t>(25 + py * 90);
            const uint8_t a = 255;

            const size_t pIdx = (static_cast<size_t>(py) * subW + px) * 4;
            patch[pIdx + 0] = r;
            patch[pIdx + 1] = g;
            patch[pIdx + 2] = b;
            patch[pIdx + 3] = a;

            const size_t eIdx = targetLayer * LayerBytes + (static_cast<size_t>(subY + py) * W + (subX + px)) * 4;
            expected[eIdx + 0] = r;
            expected[eIdx + 1] = g;
            expected[eIdx + 2] = b;
            expected[eIdx + 3] = a;
        }
    }

    TextureUpdate patchUpd{};
    patchUpd.data = patch.data();
    patchUpd.dataSize = patch.size();
    patchUpd.arrayLayer = targetLayer;
    patchUpd.dstX = subX;
    patchUpd.dstY = subY;
    patchUpd.width = subW;
    patchUpd.height = subH;
    ri.UpdateTexture(arrayTex, patchUpd);

    PumpFrames(frameIndex, 1);

    std::vector<uint8_t> readback;
    REQUIRE(ri.ReadbackTexture(arrayTex, readback));
    REQUIRE(readback.size() == expected.size());
    CHECK(std::memcmp(readback.data(), expected.data(), expected.size()) == 0);

    ri.DestroyTexture(singleLayerTex);
    ri.DestroyTexture(arrayTex);
    PumpFrames(frameIndex, 2 * MAX_FRAMES_IN_FLIGHT + 1);

    Renderer::Get().WaitIdle();
    Renderer::Get().Shutdown();
    SceneManager::Get().Shutdown();

    const TextureResourceStats finalStats = ri.GetTextureResourceStats();
    CHECK(finalStats.liveNativeTextures == 0);
    CHECK(finalStats.retiredPendingFence == 0);
    CHECK(finalStats.pendingTextures == 0);
}

TEST_CASE("Vulkan - Bindless Texture2D and Texture2DArray compute sampling via BDA")
{
    WindowProps props("BindlessTextures", BackendType::Vulkan, 128, 128, false, false, false, false);
    Window window(props);
    auto& renderer = Renderer::Get();
    renderer.Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    auto& ri = RenderInterface::Get();
    uint64_t frameIndex = 0;

    constexpr uint32_t width = 8;
    constexpr uint32_t layers = 4;
    constexpr uint32_t pixels = width * width;
    constexpr uint32_t bytes = pixels * sizeof(uint32_t);
    const auto flat = ri.CreateTexture(ImageDesc::Texture2D(width, width));
    const auto array = ri.CreateTexture(ImageDesc::Texture2DArray(width, width, layers));
    CHECK(ri.GetTextureBindlessIndex({}) == 0);
    CHECK(ri.GetTextureBindlessIndex(flat) == 0);
    CHECK(ri.GetTextureBindlessIndex(array) == 0);

    std::vector<uint32_t> expected((layers + 1) * pixels);
    for (uint32_t slice = 0; slice <= layers; ++slice)
    {
        auto* data = expected.data() + slice * pixels;
        for (uint32_t p = 0; p < pixels; ++p)
            data[p] = 0xff000000u | ((slice * 51) << 16) | ((p / width) << 8) | p;

        TextureUpdate update{};
        update.data = data;
        update.dataSize = bytes;
        update.width = update.height = width;
        update.arrayLayer = slice ? slice - 1 : 0;
        ri.UpdateTexture(slice ? array : flat, update);
    }

    struct Params
    {
        uint64_t address;
        uint32_t index, layer;
        SamplerId sampler;
        uint32_t width;
    };
    static_assert(sizeof(Params) == 24);
    auto createPipeline = [&](const uint32_t* code, size_t size, bool customLayout) {
        ComputePipelineDesc desc{};
        // Exercise both layout forms. The shader only uses the global set.
        if (customLayout)
            desc.bindings.push_back({ 0, DescriptorType::StorageBuffer, ShaderStageFlag::Compute, 1 });
        desc.computeShader.spvData = code;
        desc.computeShader.spvSize = size;
        desc.pushConstants.push_back({ ShaderStageFlag::Compute, 0, sizeof(Params) });
        return ri.CreateComputePipeline(desc);
    };
    const auto flatPipeline = createPipeline(kBindless0, sizeof(kBindless0), false);
    const auto arrayPipeline = createPipeline(kBindless1, sizeof(kBindless1), true);
    const auto output = ri.CreateBuffer({ "BindlessReadback", bytes * (layers + 1),
        BufferUsage::Storage | BufferUsage::ShaderDeviceAddress, MemoryDomain::GPUtoCPU });
    PumpFrames(frameIndex, 1);
    REQUIRE(ri.IsReady(flatPipeline));
    REQUIRE(ri.IsReady(arrayPipeline));
    REQUIRE(ri.IsReady(flat));
    REQUIRE(ri.IsReady(array));
    REQUIRE(ri.GetTextureBindlessIndex(flat) == flat.GetIndex());
    REQUIRE(ri.GetTextureBindlessIndex(array) == array.GetIndex());
    const uint64_t address = ri.GetBufferDeviceAddress(output);
    REQUIRE(address != 0);

    renderer.RequestFrame();
    auto* frame = SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
    for (uint32_t slice = 0; slice <= layers; ++slice)
    {
        const Params params{ address + slice * bytes, ri.GetTextureBindlessIndex(slice ? array : flat),
            slice ? slice - 1 : 0, static_cast<SamplerId>(slice % 4), width };
        RHI::ComputeDispatch dispatch{};
        dispatch.pipeline = slice ? arrayPipeline : flatPipeline;
        dispatch.groupCountX = dispatch.groupCountY = width;
        dispatch.pushConstantSize = sizeof(params);
        std::memcpy(dispatch.pushConstants, &params, sizeof(params));
        if (slice == layers)
            dispatch.barrier = RHI::ComputeBarrier::ComputeToHost;
        frame->preComputeDispatches.push_back(dispatch);
    }
    renderer.SubmitFrame(frame);
    renderer.WaitIdle();

    auto* buffer = RenderInterfaceImpl::Get().bufferRegistry.GetBackendResource(output);
    REQUIRE(buffer != nullptr);
    const auto* actual = static_cast<const uint32_t*>(buffer->Map());
    REQUIRE(actual != nullptr);
    for (size_t p = 0; p < expected.size(); ++p)
    {
        CAPTURE(p);
        CHECK(actual[p] == expected[p]);
    }
    buffer->Unmap();

    ri.DestroyPipeline(flatPipeline);
    ri.DestroyPipeline(arrayPipeline);
    ri.DestroyBuffer(output);
    ri.DestroyTexture(flat);
    ri.DestroyTexture(array);
    CHECK(ri.GetTextureBindlessIndex(flat) == 0);
    PumpFrames(frameIndex, 2 * MAX_FRAMES_IN_FLIGHT + 1);
    renderer.Shutdown();
    SceneManager::Get().Shutdown();
    const auto stats = ri.GetTextureResourceStats();
    CHECK(stats.liveNativeTextures == 0);
    CHECK(stats.retiredPendingFence == 0);
    CHECK(stats.pendingTextures == 0);
}

TEST_CASE("Vulkan - Mip-chain R32_Float resolution, storage descriptors, and invalid handle guards")
{
    auto& ri = RenderInterface::Get();

    CHECK(ri.GetTextureMipCount(TextureHandle{ 0 }) == 0u);
    CHECK(ri.GetTextureMipCount(TextureHandle{ 1u << 16 }) == 0u);
    CHECK(ri.GetStorageBindlessIndex(TextureHandle{ 0 }, 0) == UINT32_MAX);
    CHECK(ri.GetStorageBindlessIndex(TextureHandle{ 1u << 16 }, 0) == UINT32_MAX);

    WindowProps props("VulkanMipChainTest", BackendType::Vulkan, 64, 64, false, false, false, false);
    Window window(props);
    Renderer::Get().Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    uint64_t frameIndex = 0;

    REQUIRE(ri.SupportsStorageImages());

    auto makeStorage = [](uint32_t w, uint32_t h, uint32_t mips, PixelFormat fmt = PixelFormat::R32_Float) {
        ImageDesc d = ImageDesc::StorageTarget(w, h, fmt);
        d.mipLevels = mips;
        return d;
    };

    const TextureHandle oddTex = ri.CreateTexture(makeStorage(17, 9, 0));
    const TextureHandle oneByOne = ri.CreateTexture(makeStorage(1, 1, 0));
    const TextureHandle twoByTwo = ri.CreateTexture(makeStorage(2, 2, 0));
    const TextureHandle clampedPow2 = ri.CreateTexture(makeStorage(64, 32, 99));
    const TextureHandle explicitMips = ri.CreateTexture(makeStorage(64, 32, 3));
    const TextureHandle nonPow2Full = ri.CreateTexture(makeStorage(960, 540, 0));
    ImageDesc arrDesc = ImageDesc::Texture2DArray(8, 8, 2, PixelFormat::RGBA8_UNorm, 0);
    arrDesc.usage = arrDesc.usage | ImageUsage::Storage;
    const TextureHandle arrStorage = ri.CreateTexture(arrDesc);

    REQUIRE(oddTex.IsValid());
    REQUIRE(oneByOne.IsValid());
    REQUIRE(twoByTwo.IsValid());
    REQUIRE(clampedPow2.IsValid());
    REQUIRE(explicitMips.IsValid());
    REQUIRE(nonPow2Full.IsValid());
    REQUIRE(arrStorage.IsValid());

    CHECK(ri.GetTextureMipCount(oddTex) == 5u);
    CHECK(ri.GetTextureMipCount(oneByOne) == 1u);
    CHECK(ri.GetTextureMipCount(twoByTwo) == 2u);
    CHECK(ri.GetTextureMipCount(clampedPow2) == 7u);
    CHECK(ri.GetTextureMipCount(explicitMips) == 3u);
    CHECK(ri.GetTextureMipCount(nonPow2Full) == 10u);
    CHECK(ri.GetTextureMipCount(arrStorage) == 4u);
    CHECK(ri.GetStorageBindlessIndex(oddTex, 0) == UINT32_MAX);

    PumpFrames(frameIndex, 1);

    REQUIRE(ri.IsReady(oddTex));
    REQUIRE(ri.IsReady(oneByOne));
    REQUIRE(ri.IsReady(nonPow2Full));
    REQUIRE(ri.IsReady(arrStorage));

    std::vector<uint32_t> oddSlots;
    for (uint32_t m = 0; m < 5u; ++m)
    {
        const uint32_t slot = ri.GetStorageBindlessIndex(oddTex, m);
        CHECK(slot != UINT32_MAX);
        CHECK(std::find(oddSlots.begin(), oddSlots.end(), slot) == oddSlots.end());
        oddSlots.push_back(slot);
    }
    CHECK(ri.GetStorageBindlessIndex(oddTex, 5u) == UINT32_MAX);
    CHECK(ri.GetStorageBindlessIndex(oddTex, 16u) == UINT32_MAX);
    CHECK(ri.GetStorageBindlessIndex(oddTex, UINT32_MAX) == UINT32_MAX);

    CHECK(ri.GetStorageBindlessIndex(oneByOne, 0u) != UINT32_MAX);
    CHECK(ri.GetStorageBindlessIndex(oneByOne, 1u) == UINT32_MAX);

    for (uint32_t m = 0; m < 10u; ++m)
        CHECK(ri.GetStorageBindlessIndex(nonPow2Full, m) != UINT32_MAX);
    CHECK(ri.GetStorageBindlessIndex(nonPow2Full, 10u) == UINT32_MAX);

    CHECK(ri.GetStorageBindlessIndex(arrStorage, 0u) == UINT32_MAX);

    const uint32_t oddIndex = oddTex.GetIndex();
    const uint16_t oddGen = oddTex.GetGeneration();
    ri.DestroyTexture(oddTex);
    CHECK(ri.GetTextureMipCount(oddTex) == 0u);
    CHECK(ri.GetStorageBindlessIndex(oddTex, 0u) == UINT32_MAX);

    ri.DestroyTexture(oneByOne);
    ri.DestroyTexture(twoByTwo);
    ri.DestroyTexture(clampedPow2);
    ri.DestroyTexture(explicitMips);
    ri.DestroyTexture(nonPow2Full);
    ri.DestroyTexture(arrStorage);

    PumpFrames(frameIndex, 2 * MAX_FRAMES_IN_FLIGHT + 1);

    const TextureHandle stale{ (static_cast<uint32_t>(oddGen) << 16) | oddIndex };
    CHECK(ri.GetTextureMipCount(stale) == 0u);
    CHECK(ri.GetStorageBindlessIndex(stale, 0u) == UINT32_MAX);

    Renderer::Get().Shutdown();
    SceneManager::Get().Shutdown();
    const auto stats = ri.GetTextureResourceStats();
    CHECK(stats.liveNativeTextures == 0);
    CHECK(stats.retiredPendingFence == 0);
    CHECK(stats.pendingTextures == 0);
}

TEST_CASE("Vulkan - Multi-mip UpdateTexture validation and Texture2DArray full mip chain")
{
    WindowProps props("VulkanMultiMipTest", BackendType::Vulkan, 64, 64, false, false, false, false);
    Window window(props);
    Renderer::Get().Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    uint64_t frameIndex = 0;

    auto& ri = RenderInterface::Get();

    constexpr uint32_t W = 8;
    constexpr uint32_t H = 4;
    constexpr uint32_t Layers = 2;
    constexpr uint32_t ExpectedMips = 4; // 8x4, 4x2, 2x1, 1x1

    ImageDesc desc = ImageDesc::Texture2DArray(W, H, Layers, PixelFormat::RGBA8_UNorm_sRGB, 0);
    desc.usage = ImageUsage::Sampled | ImageUsage::CopyDst | ImageUsage::CopySrc;
    desc.debugName = "TestMultiMipArray";

    TextureHandle tex = ri.CreateTexture(desc);
    REQUIRE(tex.IsValid());
    CHECK(ri.GetTextureMipCount(tex) == ExpectedMips);

    std::vector<uint8_t> expectedMip0(static_cast<size_t>(W) * H * 4 * Layers, 0);
    std::vector<std::vector<uint8_t>> mipBuffers;
    mipBuffers.reserve(ExpectedMips * Layers);

    uint64_t expectedValidUploads = 0;
    for (uint32_t layer = 0; layer < Layers; ++layer)
    {
        for (uint32_t mip = 0; mip < ExpectedMips; ++mip)
        {
            const uint32_t mw = std::max(1u, W >> mip);
            const uint32_t mh = std::max(1u, H >> mip);
            const uint32_t pitch = (mip == 1) ? (mw * 4 + 12) : (mw * 4);
            std::vector<uint8_t> data(static_cast<size_t>(mh) * pitch, 0x7F);
            for (uint32_t y = 0; y < mh; ++y)
            {
                for (uint32_t x = 0; x < mw; ++x)
                {
                    const uint8_t r = static_cast<uint8_t>(20 + layer * 80 + mip * 25 + x * 7);
                    const uint8_t g = static_cast<uint8_t>(40 + layer * 60 + mip * 20 + y * 11);
                    const uint8_t b = static_cast<uint8_t>(60 + ((x + y + mip + layer) & 1u) * 150);
                    const uint8_t a = 255;

                    const size_t sIdx = static_cast<size_t>(y) * pitch + x * 4;
                    data[sIdx + 0] = r;
                    data[sIdx + 1] = g;
                    data[sIdx + 2] = b;
                    data[sIdx + 3] = a;

                    if (mip == 0)
                    {
                        const size_t eIdx = (static_cast<size_t>(layer) * W * H + static_cast<size_t>(y) * W + x) * 4;
                        expectedMip0[eIdx + 0] = r;
                        expectedMip0[eIdx + 1] = g;
                        expectedMip0[eIdx + 2] = b;
                        expectedMip0[eIdx + 3] = a;
                    }
                }
            }

            TextureUpdate upd{};
            upd.data = data.data();
            upd.dataSize = data.size();
            upd.mipLevel = mip;
            upd.arrayLayer = layer;
            upd.width = mw;
            upd.height = mh;
            upd.srcRowPitch = (mip == 1) ? pitch : 0;
            ri.UpdateTexture(tex, upd);
            ++expectedValidUploads;
            mipBuffers.push_back(std::move(data));
        }
    }

    const uint32_t beforeFailed = ri.GetTextureResourceStats().failedRequests;
    uint8_t dummy[64]{};
    // mipLevel == mipCount
    {
        TextureUpdate bad{};
        bad.data = dummy;
        bad.dataSize = sizeof(dummy);
        bad.mipLevel = ExpectedMips;
        bad.width = 1;
        bad.height = 1;
        ri.UpdateTexture(tex, bad);
    }
    // mipLevel way out of range
    {
        TextureUpdate bad{};
        bad.data = dummy;
        bad.dataSize = sizeof(dummy);
        bad.mipLevel = UINT32_MAX;
        bad.width = 1;
        bad.height = 1;
        ri.UpdateTexture(tex, bad);
    }
    // Oversized width/height for mip 2 (2x1)
    {
        TextureUpdate bad{};
        bad.data = dummy;
        bad.dataSize = sizeof(dummy);
        bad.mipLevel = 2;
        bad.width = 3;
        bad.height = 1;
        ri.UpdateTexture(tex, bad);
    }
    // Non-zero offset overflowing mip 3 tail (1x1)
    {
        TextureUpdate bad{};
        bad.data = dummy;
        bad.dataSize = sizeof(dummy);
        bad.mipLevel = 3;
        bad.dstX = 1;
        bad.width = 1;
        bad.height = 1;
        ri.UpdateTexture(tex, bad);
    }
    // Oversized data shortfall for mip 1 (4x2 requires 32 bytes)
    {
        TextureUpdate bad{};
        bad.data = dummy;
        bad.dataSize = 28;
        bad.mipLevel = 1;
        bad.width = 4;
        bad.height = 2;
        ri.UpdateTexture(tex, bad);
    }
    CHECK(ri.GetTextureResourceStats().failedRequests == beforeFailed + 5);

    PumpFrames(frameIndex, 1);
    REQUIRE(ri.IsReady(tex));
    CHECK(ri.GetStagedTextureUpdateCount(tex) == expectedValidUploads);

    {
        const Texture* native = RenderInterfaceImpl::Get().textureRegistry.GetBackendResource(tex);
        REQUIRE(native != nullptr);
        CHECK(native->GetMipLevels() == ExpectedMips);
        CHECK(native->GetArrayLayers() == Layers);
        CHECK(native->GetViewType() == ImageViewType::View2DArray);
        CHECK(native->IsArray());
    }

    // Re-upload mip 3 tail (1x1) on a subsequent frame to test ShaderReadOnlyOptimal -> TransferDst -> ShaderReadOnlyOptimal
    {
        uint8_t tailPixel[4] = { 255, 128, 64, 255 };
        TextureUpdate tail{};
        tail.data = tailPixel;
        tail.dataSize = sizeof(tailPixel);
        tail.mipLevel = 3;
        tail.arrayLayer = 1;
        tail.width = 1;
        tail.height = 1;
        ri.UpdateTexture(tex, tail);
        ++expectedValidUploads;
    }

    PumpFrames(frameIndex, 1);
    CHECK(ri.GetStagedTextureUpdateCount(tex) == expectedValidUploads);

    std::vector<uint8_t> readback;
    REQUIRE(ri.ReadbackTexture(tex, readback));
    REQUIRE(readback.size() == expectedMip0.size());
    CHECK(std::memcmp(readback.data(), expectedMip0.data(), expectedMip0.size()) == 0);

    ri.DestroyTexture(tex);
    PumpFrames(frameIndex, 2 * MAX_FRAMES_IN_FLIGHT + 1);
    Renderer::Get().Shutdown();
    SceneManager::Get().Shutdown();

    const auto stats = ri.GetTextureResourceStats();
    CHECK(stats.liveNativeTextures == 0);
    CHECK(stats.retiredPendingFence == 0);
    CHECK(stats.pendingTextures == 0);
}


TEST_CASE("Vulkan - Image3D volume upload, View3D metadata, and readback")
{
    WindowProps props("VulkanVolumeTest", BackendType::Vulkan, 128, 128, false, false, false, false);
    Window window(props);

    Renderer::Get().Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    uint64_t frameIndex = 0;

    auto& ri = RenderInterface::Get();

    constexpr uint32_t W = 4;
    constexpr uint32_t H = 4;
    constexpr uint32_t D = 4;

    ImageDesc desc = ImageDesc::Volume(W, H, D, PixelFormat::RGBA8_UNorm);
    desc.usage = ImageUsage::Sampled | ImageUsage::CopyDst | ImageUsage::CopySrc;
    desc.debugName = "TestVolume3D";

    TextureHandle vol = ri.CreateTexture(desc);
    REQUIRE(vol.IsValid());

    std::vector<uint8_t> expected(W * H * D * 4, 0);
    for (uint32_t z = 0; z < D; ++z)
    {
        for (uint32_t y = 0; y < H; ++y)
        {
            for (uint32_t x = 0; x < W; ++x)
            {
                const size_t idx = ((z * H + y) * W + x) * 4;
                expected[idx + 0] = static_cast<uint8_t>(x * 60 + 10);
                expected[idx + 1] = static_cast<uint8_t>(y * 60 + 15);
                expected[idx + 2] = static_cast<uint8_t>(z * 60 + 20);
                expected[idx + 3] = 255;
            }
        }
    }

    TextureUpdate upd{};
    upd.data = expected.data();
    upd.dataSize = expected.size();
    upd.width = W;
    upd.height = H;
    upd.depth = D;
    ri.UpdateTexture(vol, upd);

    PumpFrames(frameIndex, 1);
    REQUIRE(ri.IsReady(vol));
    CHECK(ri.GetStagedTextureUpdateCount(vol) == 1);
    CHECK(ri.GetTextureBindlessIndex(vol) == vol.GetIndex());

    {
        const Texture* native = RenderInterfaceImpl::Get().textureRegistry.GetBackendResource(vol);
        REQUIRE(native != nullptr);
        CHECK(native->GetWidth() == W);
        CHECK(native->GetHeight() == H);
        CHECK(native->GetDepth() == D);
        CHECK(native->GetViewType() == ImageViewType::View3D);
        CHECK(native->IsVolume());
    }

    std::vector<uint8_t> readback;
    REQUIRE(ri.ReadbackTexture(vol, readback));
    REQUIRE(readback.size() == expected.size());
    CHECK(std::memcmp(readback.data(), expected.data(), expected.size()) == 0);

    ri.DestroyTexture(vol);
    PumpFrames(frameIndex, 2 * MAX_FRAMES_IN_FLIGHT + 1);
    Renderer::Get().WaitIdle();
    Renderer::Get().Shutdown();
    SceneManager::Get().Shutdown();
}

TEST_CASE("Vulkan - persistentStorageUsed tracks storage texture lifecycle")
{
    WindowProps props("VulkanPersistentStorageUsedTest", BackendType::Vulkan, 64, 64, false, false, false, false);
    Window window(props);

    Renderer::Get().Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    uint64_t frameIndex = 0;

    auto& ri = RenderInterface::Get();
    REQUIRE(ri.SupportsStorageImages());

    const uint32_t baseline = ri.GetRenderGraphStats().persistentStorageUsed;

    ImageDesc desc = ImageDesc::StorageTarget(16, 16, PixelFormat::RGBA8_UNorm);
    desc.debugName = "TestPersistentStorageTex";
    TextureHandle tex = ri.CreateTexture(desc);
    REQUIRE(tex.IsValid());

    PumpFrames(frameIndex, 1);
    REQUIRE(ri.IsReady(tex));
    CHECK(ri.GetRenderGraphStats().persistentStorageUsed == baseline + 1);

    ri.DestroyTexture(tex);
    PumpFrames(frameIndex, 2 * MAX_FRAMES_IN_FLIGHT + 1);
    CHECK(ri.GetRenderGraphStats().persistentStorageUsed == baseline);

    Renderer::Get().WaitIdle();
    Renderer::Get().Shutdown();
    SceneManager::Get().Shutdown();
}
