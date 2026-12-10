#include <doctest.h>
#include <Engine/Window.h>
#include <Engine/Graphics/RenderInterface.h>
#include <Engine/Graphics/ImageDesc.h>
#include <Engine/Graphics/FrameData.h>
#include <Engine/Scene/SceneManager.h>
#include <Engine/UI/UIContext.h>
#include <Engine/UI/UIBuilder.h>
#include "Graphics/Renderer/Renderer.h"
#include <cstdint>
#include <vector>

namespace
{
    using namespace Zero;

    struct PixelRGBA
    {
        uint8_t r, g, b, a;
    };

    PixelRGBA SamplePixel(const std::vector<uint8_t>& buf, uint32_t w, uint32_t x, uint32_t y)
    {
        const size_t idx = (static_cast<size_t>(y) * w + x) * 4;
        return { buf[idx + 0], buf[idx + 1], buf[idx + 2], buf[idx + 3] };
    }
}

TEST_CASE("VulkanUI - Zero active scenes render, UV orientation, painter alpha, nested clip, wireframe isolation, resize")
{
    constexpr uint32_t W = 256;
    constexpr uint32_t H = 256;

    WindowProps props("VulkanUITest", BackendType::Vulkan, W, H, false, false, false, false);
    Window window(props);

    Renderer::Get().Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    SceneManager::Get().SetSceneActive(MainSceneId, false); // Zero active scenes

    auto& ri = RenderInterface::Get();

    // Upload asymmetric 2x2 sRGB texture: TL=Red, TR=Green, BL=Blue, BR=Yellow
    ImageDesc texDesc = ImageDesc::Texture2D(2, 2, PixelFormat::RGBA8_UNorm_sRGB);
    texDesc.debugName = "UITestOrientation2x2";
    TextureHandle tex = ri.CreateTexture(texDesc);
    REQUIRE(tex.IsValid());

    const uint8_t pixels2x2[16] = {
        255,   0,   0, 255,   // (0,0) Top-Left: Red
          0, 255,   0, 255,   // (1,0) Top-Right: Green
          0,   0, 255, 255,   // (0,1) Bottom-Left: Blue
        255, 255,   0, 255    // (1,1) Bottom-Right: Yellow
    };
    TextureUpdate texUpd{};
    texUpd.data = pixels2x2;
    texUpd.dataSize = sizeof(pixels2x2);
    texUpd.width = 2;
    texUpd.height = 2;
    ri.UpdateTexture(tex, texUpd);

    UIContext uiCtx;
    const UIImageId imgId = uiCtx.RegisterTexture(tex, 2, 2);

    uint64_t frameIndex = 0;

    // Frame 0: let texture creation & upload complete before UI binds it
    {
        Renderer::Get().RequestFrame();
        FrameData* frame = SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
        REQUIRE(ri.IsReady(tex));
    }

    auto buildAndRenderUI = [&](bool armCapture, bool wireframeFlag) {
        if (armCapture)
            ri.ArmFrameCapture();

        Renderer::Get().RequestFrame();
        FrameData* frame = SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
        REQUIRE(frame != nullptr);
        CHECK(frame->sceneCount == 0);
        CHECK(frame->drawPackets.empty());
        frame->wireframe = wireframeFlag;

        auto [winW, winH] = window.GetWindowSize();
        auto [fbW, fbH] = window.GetFrameBufferSize();
        uiCtx.SetViewport(winW, winH, fbW, fbH, 1.0f, 1.0f, 1);

        UIBuilder& ui = uiCtx.BeginLayout();
        {
            UIContainerDesc root{};
            root.key = "Root";
            root.sizing = UISizing::Fixed(static_cast<float>(W), static_cast<float>(H));
            auto rScope = ui.BeginContainer(root);

            // 1. UV orientation check at (16, 16) size 64x64 using floating placement
            {
                UIContainerDesc imgBox{};
                imgBox.key = "ImgFloat";
                imgBox.sizing = UISizing::Fixed(64.0f, 64.0f);
                imgBox.floating.attachTo = UIFloatingAttachTo::Root;
                imgBox.floating.offset = { 16.0f, 16.0f };
                auto s = ui.BeginContainer(imgBox);
                // Sample near texel centers (0.25 and 0.75) so linear clamp keeps pure colors
                ui.Image({ imgId, UIColor::White(), {}, 0.0f, 0.0f, 1.0f, 1.0f }, UISizing::Fixed(64.0f, 64.0f), "OrientationImg");
            }

            // 2. Painter order + translucent blend at (100, 16) 60x60 opaque Red, overlaid with (110, 26) 40x40 50% Green
            {
                UIContainerDesc redBox{};
                redBox.key = "OpaqueRed";
                redBox.sizing = UISizing::Fixed(60.0f, 60.0f);
                redBox.backgroundColor = UIColor::RGBA(255, 0, 0, 255);
                redBox.floating.attachTo = UIFloatingAttachTo::Root;
                redBox.floating.offset = { 100.0f, 16.0f };
                auto s = ui.BeginContainer(redBox);
            }
            {
                UIContainerDesc greenOverlay{};
                greenOverlay.key = "TranslucentGreen";
                greenOverlay.sizing = UISizing::Fixed(40.0f, 40.0f);
                greenOverlay.backgroundColor = UIColor::RGBA(0, 255, 0, 128);
                greenOverlay.floating.attachTo = UIFloatingAttachTo::Root;
                greenOverlay.floating.offset = { 110.0f, 26.0f };
                greenOverlay.floating.zIndex = 1;
                auto s = ui.BeginContainer(greenOverlay);
            }

            // 3. Clipped container at (16, 100) 40x40 with 100x40 Blue child
            {
                UIContainerDesc clipBox{};
                clipBox.key = "ClipBox";
                clipBox.sizing = UISizing::Fixed(40.0f, 40.0f);
                clipBox.clip = { true, true, {} };
                clipBox.floating.attachTo = UIFloatingAttachTo::Root;
                clipBox.floating.offset = { 16.0f, 100.0f };
                auto cs = ui.BeginContainer(clipBox);

                UIContainerDesc blueChild{};
                blueChild.key = "BlueChild";
                blueChild.sizing = UISizing::Fixed(100.0f, 40.0f);
                blueChild.backgroundColor = UIColor::RGBA(0, 0, 255, 255);
                auto bs = ui.BeginContainer(blueChild);
            }
        }
        uiCtx.EndLayout(frame->ui);

        Renderer::Get().SubmitFrame(frame);
        Renderer::Get().WaitIdle();
    };

    // Frame 1: Render UI with wireframe=true to prove UI is isolated from scene wireframe mode
    buildAndRenderUI(true, true);

    std::vector<uint8_t> captured;
    uint32_t capW = 0, capH = 0;
    REQUIRE(ri.ReadCapturedFrame(captured, capW, capH));
    REQUIRE(capW == W);
    REQUIRE(capH == H);

    // Clear color check at untouched corner (240, 240)
    const PixelRGBA bg = SamplePixel(captured, capW, 240, 240);
    CHECK(bg.b > bg.r);

    // UV orientation check (sample near the 4 corners of the 64x64 quad at [16..80, 16..80])
    const PixelRGBA tl = SamplePixel(captured, capW, 20, 20);
    const PixelRGBA tr = SamplePixel(captured, capW, 76, 20);
    const PixelRGBA bl = SamplePixel(captured, capW, 20, 76);
    const PixelRGBA br = SamplePixel(captured, capW, 76, 76);
    CHECK(tl.r > 240); CHECK(tl.g < 15);  CHECK(tl.b < 15);  // Red
    CHECK(tr.r < 15);  CHECK(tr.g > 240); CHECK(tr.b < 15);  // Green
    CHECK(bl.r < 15);  CHECK(bl.g < 15);  CHECK(bl.b > 240); // Blue
    CHECK(br.r > 240); CHECK(br.g > 240); CHECK(br.b < 15);  // Yellow

    // Solid interior & wireframe isolation at (102, 18)
    const PixelRGBA solidRed = SamplePixel(captured, capW, 102, 18);
    CHECK(solidRed.r == 255);
    CHECK(solidRed.g == 0);
    CHECK(solidRed.b == 0);

    // Painter order + linear premultiplied blend at (130, 45)
    const PixelRGBA blended = SamplePixel(captured, capW, 130, 45);
    CHECK(blended.r > 165);
    CHECK(blended.r < 205);
    CHECK(blended.g > 165);
    CHECK(blended.g < 205);
    CHECK(blended.b < 5);

    // Scissor clip check: inside (30, 115) is Blue, outside (70, 115) matches clear background
    const PixelRGBA insideClip = SamplePixel(captured, capW, 30, 115);
    const PixelRGBA outsideClip = SamplePixel(captured, capW, 70, 115);
    CHECK(insideClip.r == 0);
    CHECK(insideClip.g == 0);
    CHECK(insideClip.b == 255);
    CHECK(outsideClip.r == bg.r);
    CHECK(outsideClip.g == bg.g);
    CHECK(outsideClip.b == bg.b);

    // Exercise resize / swapchain recreation + subsequent draw
    Renderer::Get().OnRenderSurfaceResize();
    buildAndRenderUI(false, false);

    uiCtx.UnregisterTexture(imgId);
    ri.DestroyTexture(tex);

    Renderer::Get().WaitIdle();
    Renderer::Get().Shutdown();
    SceneManager::Get().Shutdown();

    CHECK(ri.GetTextureResourceStats().liveNativeTextures == 0);
}

TEST_CASE("VulkanUI - Wrapped accented text, rounded border, tinted icon, atlas growth, and DPI change in flight")
{
    constexpr uint32_t W = 320;
    constexpr uint32_t H = 240;

    WindowProps props("VulkanUITextTest", BackendType::Vulkan, W, H, false, false, false, false);
    Window window(props);

    Renderer::Get().Init(RHI::API::Vulkan, &window);
    SceneManager::Get().Init();
    SceneManager::Get().SetSceneActive(MainSceneId, false);

    auto& ri = RenderInterface::Get();

    // 2x2 white icon texture for tint test
    ImageDesc iconDesc = ImageDesc::Texture2D(2, 2, PixelFormat::RGBA8_UNorm_sRGB);
    TextureHandle iconTex = ri.CreateTexture(iconDesc);
    const uint8_t whitePixels[16] = {
        255, 255, 255, 255, 255, 255, 255, 255,
        255, 255, 255, 255, 255, 255, 255, 255
    };
    TextureUpdate iconUpd{ whitePixels, sizeof(whitePixels), 0, 0, 2, 2, 0, 0, 0 };
    ri.UpdateTexture(iconTex, iconUpd);

    UIConfig uiCfg{};
    uiCfg.atlasPageWidth = 128;
    uiCfg.atlasPageHeight = 128;
    uiCfg.maxAtlasBytes = 128 * 128 * 4 * 4;
    UIContext uiCtx(uiCfg);
    const UIImageId iconId = uiCtx.RegisterTexture(iconTex, 2, 2);

    uint64_t frameIndex = 0;

    // Upload icon first
    {
        Renderer::Get().RequestFrame();
        FrameData* f = SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
        Renderer::Get().SubmitFrame(f);
        Renderer::Get().WaitIdle();
    }

    // Queue multiple frames with DPI changes and varying font sizes to force atlas growth while frames are in flight
    const float scales[3] = { 1.0f, 1.5f, 2.0f };
    const uint16_t sizes[3] = { 18, 28, 36 };
    for (int i = 0; i < 3; ++i)
    {
        if (i == 2)
            ri.ArmFrameCapture();

        Renderer::Get().RequestFrame();
        FrameData* f = SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
        auto [winW, winH] = window.GetWindowSize();
        auto [fbW, fbH] = window.GetFrameBufferSize();
        uiCtx.SetViewport(winW, winH, fbW, fbH, scales[i], 1.0f, 1);

        UIBuilder& ui = uiCtx.BeginLayout();
        {
            UIContainerDesc card{};
            card.key = "Card";
            card.direction = UILayoutDirection::TopToBottom;
            card.sizing = UISizing::Fixed(140.0f, 110.0f);
            card.padding = UIPadding::All(8);
            card.gap = 6;
            card.backgroundColor = UIColor::RGBA(20, 24, 34, 255);
            card.cornerRadius = UICornerRadius::All(8.0f);
            card.border = UIBorderConfig::Outside(2, UIColor::RGBA(230, 190, 80, 255));
            card.clip = { false, true, { 0.0f, 0.0f } };
            auto cs = ui.BeginContainer(card);

            ui.Image({ iconId, UIColor::RGBA(220, 40, 40, 255) }, UISizing::Fixed(16.0f, 16.0f), "TintedIcon");
            ui.Text("Caf\xC3\xA9 na\xC3\xAFve wrapping text test!", { UIColor::White(), UIFontId{0}, sizes[i] });
        }
        uiCtx.EndLayout(f->ui);
        Renderer::Get().SubmitFrame(f);
    }

    Renderer::Get().WaitIdle();

    std::vector<uint8_t> captured;
    uint32_t capW = 0, capH = 0;
    REQUIRE(ri.ReadCapturedFrame(captured, capW, capH));
    REQUIRE(capW == W);
    REQUIRE(capH == H);

    // Check tinted icon area inside card (x ~ 24, y ~ 24 in 2x DPI framebuffer -> ~16..48)
    bool foundRedIconPixel = false;
    bool foundBrightTextPixel = false;
    for (uint32_t y = 10; y < 200; ++y)
    {
        for (uint32_t x = 10; x < 260; ++x)
        {
            const PixelRGBA p = SamplePixel(captured, capW, x, y);
            if (p.r > 200 && p.g < 60 && p.b < 60)
                foundRedIconPixel = true;
            if (p.r > 200 && p.g > 200 && p.b > 200)
                foundBrightTextPixel = true;
        }
    }
    CHECK(foundRedIconPixel);
    CHECK(foundBrightTextPixel);
    CHECK(uiCtx.GetFontStats().atlasPageCount >= 2); // Forced atlas growth!

    uiCtx.UnregisterTexture(iconId);
    ri.DestroyTexture(iconTex);

    // Destroy UIContext BEFORE Renderer::Shutdown() so atlas pages are retired cleanly
    {
        UIContext dummy = std::move(uiCtx);
    }
    Renderer::Get().WaitIdle();
    Renderer::Get().Shutdown();
    SceneManager::Get().Shutdown();

    CHECK(ri.GetTextureResourceStats().liveNativeTextures == 0);
}
