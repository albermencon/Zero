#include <doctest.h>
#include <Engine/Window.h>
#include <Engine/Graphics/RenderInterface.h>
#include <Engine/Graphics/ImageDesc.h>
#include <Engine/Graphics/FrameData.h>
#include <Engine/Scene/SceneManager.h>
#include "Graphics/Renderer/Renderer.h"
#include "Graphics/Renderer/RenderInterfaceImpl.h"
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
    // 3D texture
    {
        ImageDesc d = ImageDesc::Volume(4, 4, 4, PixelFormat::RGBA8_UNorm);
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
    PumpFrames(frameIndex, MAX_FRAMES_IN_FLIGHT + 2);
    CHECK(ri.GetTextureResourceStats().liveNativeTextures == 0);
    CHECK(ri.GetTextureResourceStats().retiredPendingFence == 0);

    TextureHandle newHandle = ri.CreateTexture(desc);
    REQUIRE(newHandle.IsValid());
    CHECK(newHandle.GetGeneration() != oldHandle.GetGeneration());
    ri.UpdateTexture(newHandle, fullUpd);
    PumpFrames(frameIndex, 1);
    REQUIRE(ri.IsReady(newHandle));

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
