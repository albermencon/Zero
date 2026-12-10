#include <doctest.h>
#include <Engine/UI/UIContext.h>
#include <Engine/UI/UIBuilder.h>
#include <Engine/UI/UIFrame.h>
#include <Engine/ApplicationEvent.h>
#include <Engine/KeyEvent.h>
#include <Engine/MouseEvent.h>
#include <Engine/Input/Input.h>
#include <Engine/Input/KeyCode.h>
#include <Engine/Input/MouseButton.h>
#include <Engine/Graphics/FrameData.h>
#include <Engine/Graphics/VertexLayout.h>
#include <cstring>
#include <string>

namespace
{
    using namespace Zero;

    void BuildNestedScopeHelper(UIBuilder& ui)
    {
        auto row = ui.Row("HelperRow", UISizing::Fixed(200.0f, 50.0f));
        UIContainerDesc child{};
        child.key = "HelperChild";
        child.sizing = UISizing::Fixed(60.0f, 30.0f);
        child.backgroundColor = UIColor::RGBA(10, 20, 30, 255);
        auto c = ui.BeginContainer(child);
        // UIScope closes automatically on return
    }

    struct CustomLinePayload
    {
        float x0, y0, x1, y1;
        float thickness;
        UIColor color;
    };

    void DrawCustomCrosshair(UICustomDrawCtx& ctx, const UIRect& bounds, UIColor bg, const CustomLinePayload& p)
    {
        (void)bg;
        ctx.AddLine({ bounds.x + p.x0, bounds.y + p.y0 }, { bounds.x + p.x1, bounds.y + p.y1 }, p.thickness, p.color);
    }
}

TEST_CASE("UI - Vertex layout matches Pos2_UV2_Col4")
{
    CHECK(sizeof(UIVertex) == Layouts::Pos2_UV2_Col4.bindingData()[0].stride);
    CHECK(Layouts::Pos2_UV2_Col4.bindingData()[0].stride == 20);
    CHECK(offsetof(UIVertex, x) == Layouts::Pos2_UV2_Col4.attributeData()[0].offset);
    CHECK(offsetof(UIVertex, u) == Layouts::Pos2_UV2_Col4.attributeData()[1].offset);
    CHECK(offsetof(UIVertex, r) == Layouts::Pos2_UV2_Col4.attributeData()[2].offset);
}

TEST_CASE("UI - Context lifecycle, nested RAII scopes, resize, and error callback")
{
    UIContext ctx;
    int errorCount = 0;
    UIErrorType lastType = UIErrorType::InternalError;

    struct ErrorCapture { int* count; UIErrorType* type; } capture{ &errorCount, &lastType };
    ctx.SetErrorCallback([](const UIErrorInfo& info, void* userData) {
        auto* c = static_cast<ErrorCapture*>(userData);
        (*c->count)++;
        *c->type = info.type;
    }, &capture);

    ctx.SetViewport(1280, 720, 1280, 720, 1.0f, 1.0f, 10);

    UIFrame frame;
    {
        UIBuilder& ui = ctx.BeginLayout();
        ui.PushScreenScope("HUD");
        BuildNestedScopeHelper(ui);
        ui.PopScreenScope();
        ctx.EndLayout(frame);
    }

    CHECK(ctx.GetErrorCount() == 0);
    CHECK(errorCount == 0);
    CHECK(frame.layoutWidth == doctest::Approx(1280.0f));
    CHECK(frame.layoutHeight == doctest::Approx(720.0f));
    CHECK(frame.framebufferWidth == 1280);
    CHECK(frame.framebufferHeight == 720);
    CHECK(frame.surfaceRevision == 10);
    CHECK(frame.batches.size() == 1);
    CHECK(frame.vertices.size() == 4);
    CHECK(frame.indices.size() == 6);

    // Check coordinates of HelperChild (at 0,0 with size 60x30)
    CHECK(frame.vertices[0].x == doctest::Approx(0.0f));
    CHECK(frame.vertices[0].y == doctest::Approx(0.0f));
    CHECK(frame.vertices[2].x == doctest::Approx(60.0f));
    CHECK(frame.vertices[2].y == doctest::Approx(30.0f));
    CHECK(frame.vertices[0].r == 10);
    CHECK(frame.vertices[0].g == 20);
    CHECK(frame.vertices[0].b == 30);
    CHECK(frame.vertices[0].a == 255);

    // Resize and verify DPI scaling policy: layout = fb / (monitorScale * userScale)
    ctx.SetViewport(1920, 1080, 1920, 1080, 1.5f, 1.0f, 11);
    CHECK(ctx.GetLayoutWidth() == doctest::Approx(1280.0f));
    CHECK(ctx.GetLayoutHeight() == doctest::Approx(720.0f));
    const UIVec2 lp = ctx.WindowToLayout(960.0f, 540.0f);
    CHECK(lp.x == doctest::Approx(640.0f));
    CHECK(lp.y == doctest::Approx(360.0f));

    // Duplicate ID triggers error callback
    {
        UIBuilder& ui = ctx.BeginLayout();
        UIContainerDesc d{};
        d.key = "Dup";
        d.sizing = UISizing::Fixed(10.0f, 10.0f);
        auto a = ui.BeginContainer(d);
        a.Close();
        auto b = ui.BeginContainer(d);
        b.Close();
        ctx.EndLayout(frame);
    }
    CHECK(ctx.GetErrorCount() == 1);
    CHECK(errorCount == 1);
    CHECK(lastType == UIErrorType::DuplicateId);
}

TEST_CASE("UI - Stable IDs across list reordering and screen/parent scoping")
{
    UIContext ctx;
    ctx.SetViewport(800, 600, 800, 600);

    UIElementId idAlphaOrder1{};
    UIElementId idBetaOrder1{};
    UIElementId idAlphaOrder2{};
    UIElementId idBetaOrder2{};
    UIElementId idOtherScreen{};

    UIFrame frame;
    {
        UIBuilder& ui = ctx.BeginLayout();
        ui.PushScreenScope("Inventory");
        {
            auto list = ui.Column("List", UISizing::Fixed(200.0f, 200.0f));
            idAlphaOrder1 = ui.MakeId("Item_Stone");
            idBetaOrder1 = ui.MakeId("Item_Wood");
        }
        ui.PopScreenScope();
        ui.PushScreenScope("Crafting");
        {
            auto list = ui.Column("List", UISizing::Fixed(200.0f, 200.0f));
            idOtherScreen = ui.MakeId("Item_Stone");
        }
        ui.PopScreenScope();
        ctx.EndLayout(frame);
    }

    {
        UIBuilder& ui = ctx.BeginLayout();
        ui.PushScreenScope("Inventory");
        {
            auto list = ui.Column("List", UISizing::Fixed(200.0f, 200.0f));
            // Reversed order
            idBetaOrder2 = ui.MakeId("Item_Wood");
            idAlphaOrder2 = ui.MakeId("Item_Stone");
        }
        ui.PopScreenScope();
        ctx.EndLayout(frame);
    }

    CHECK(idAlphaOrder1.IsValid());
    CHECK(idBetaOrder1.IsValid());
    CHECK(idAlphaOrder1 == idAlphaOrder2);
    CHECK(idBetaOrder1 == idBetaOrder2);
    CHECK(idAlphaOrder1 != idBetaOrder1);
    CHECK(idAlphaOrder1 != idOtherScreen);
}

TEST_CASE("UI - Owned packet survives temporary strings, two layouts, and FrameData::Clear retains capacity")
{
    UIContext ctx;
    ctx.SetViewport(1280, 720, 1280, 720);

    FrameData frameData;
    {
        UIBuilder& ui = ctx.BeginLayout();
        {
            auto root = ui.Column("Root", UISizing::Fixed(400.0f, 200.0f));
            {
                std::string tempLabel = "Dynamic formatted label #42";
                ui.Text(tempLabel, { UIColor::White(), UIFontId{0}, 16 });
                tempLabel.assign(tempLabel.size(), 'X');
            }
            UIContainerDesc panel{};
            panel.key = "Panel";
            panel.sizing = UISizing::Fixed(120.0f, 40.0f);
            panel.backgroundColor = UIColor::RGBA(200, 100, 50, 255);
            auto p = ui.BeginContainer(panel);
        }
        ctx.EndLayout(frameData.ui);
    }

    const size_t savedVertices = frameData.ui.vertices.size();
    const size_t savedIndices = frameData.ui.indices.size();
    const size_t savedBatches = frameData.ui.batches.size();
    REQUIRE(savedBatches == 2); // Text glyph atlas batch + untextured Panel batch
    CHECK(frameData.ui.batches[0].texture.IsValid());
    CHECK(!frameData.ui.batches[1].texture.IsValid());

    // Run two subsequent unrelated layouts into a different frame
    UIFrame otherFrame;
    for (int i = 0; i < 2; ++i)
    {
        UIBuilder& ui = ctx.BeginLayout();
        {
            UIContainerDesc d{};
            d.key = "Other";
            d.sizing = UISizing::Fixed(10.0f, 10.0f);
            d.backgroundColor = UIColor::RGBA(1, 2, 3, 255);
            auto s = ui.BeginContainer(d);
        }
        ctx.EndLayout(otherFrame);
    }

    CHECK(frameData.ui.vertices.size() == savedVertices);
    CHECK(frameData.ui.indices.size() == savedIndices);
    CHECK(frameData.ui.batches.size() == savedBatches);
    const size_t panelFirstVert = frameData.ui.batches[1].firstIndex / 6 * 4;
    REQUIRE(panelFirstVert < frameData.ui.vertices.size());
    CHECK(frameData.ui.vertices[panelFirstVert].r == 200);
    CHECK(frameData.ui.vertices[panelFirstVert].g == 100);
    CHECK(frameData.ui.vertices[panelFirstVert].b == 50);

    // Clear preserves capacity
    const size_t capVerts = frameData.ui.vertices.capacity();
    const size_t capIndices = frameData.ui.indices.capacity();
    frameData.Clear();
    CHECK(frameData.ui.vertices.empty());
    CHECK(frameData.ui.indices.empty());
    CHECK(frameData.ui.batches.empty());
    CHECK(frameData.ui.vertices.capacity() >= capVerts);
    CHECK(frameData.ui.indices.capacity() >= capIndices);

    // Empty frame after populated one emits zero batches
    {
        UIBuilder& ui = ctx.BeginLayout();
        (void)ui;
        ctx.EndLayout(otherFrame);
    }
    CHECK(otherFrame.batches.empty());
    CHECK(otherFrame.vertices.empty());
    CHECK(otherFrame.indices.empty());
}

TEST_CASE("UI - Clipping stack, selective axes, empty intersection, and clip restoration")
{
    UIContext ctx;
    ctx.SetViewport(1000, 800, 1000, 800);

    UIFrame frame;
    {
        UIBuilder& ui = ctx.BeginLayout();
        {
            auto root = ui.Column("Root", UISizing::Fixed(1000.0f, 800.0f));

            // 1. Unclipped quad before scissor
            {
                UIContainerDesc pre{};
                pre.key = "Pre";
                pre.sizing = UISizing::Fixed(50.0f, 50.0f);
                pre.backgroundColor = UIColor::RGBA(255, 0, 0, 255);
                auto s = ui.BeginContainer(pre);
            }

            // 2. Vertical-only scroll clip at y=50..250 (x remains 0..1000)
            {
                UIContainerDesc vclip{};
                vclip.key = "VClip";
                vclip.direction = UILayoutDirection::TopToBottom;
                vclip.sizing = UISizing::Fixed(300.0f, 200.0f);
                vclip.clip = { false, true, {} };
                auto vc = ui.BeginContainer(vclip);

                {
                    UIContainerDesc child1{};
                    child1.key = "InsideVClip";
                    child1.sizing = UISizing::Fixed(80.0f, 40.0f);
                    child1.backgroundColor = UIColor::RGBA(0, 255, 0, 255);
                    auto c1 = ui.BeginContainer(child1);
                }

                // Spacer pushes EmptyClip to y = 50 + 40 + 180 = 270, below VClip's bottom (y = 250)
                {
                    UIContainerDesc spacer{};
                    spacer.key = "Spacer";
                    spacer.sizing = UISizing::Fixed(10.0f, 180.0f);
                    auto sp = ui.BeginContainer(spacer);
                }

                // Nested clip positioned outside VClip's vertical range (y=270..370 vs y=50..250) -> empty intersection
                {
                    UIContainerDesc emptyClip{};
                    emptyClip.key = "EmptyClip";
                    emptyClip.sizing = UISizing::Fixed(100.0f, 100.0f);
                    emptyClip.clip = { true, true, {} };
                    auto ec = ui.BeginContainer(emptyClip);

                    UIContainerDesc hidden{};
                    hidden.key = "HiddenChild";
                    hidden.sizing = UISizing::Fixed(40.0f, 40.0f);
                    hidden.backgroundColor = UIColor::RGBA(0, 0, 255, 255);
                    auto h = ui.BeginContainer(hidden);
                }
            }

            // 3. After clip pop, previous full viewport clip is restored
            {
                UIContainerDesc post{};
                post.key = "Post";
                post.sizing = UISizing::Fixed(50.0f, 50.0f);
                post.backgroundColor = UIColor::RGBA(255, 255, 0, 255);
                auto s = ui.BeginContainer(post);
            }
        }
        ctx.EndLayout(frame);
    }

    // Should have 3 batches: Pre (full viewport), InsideVClip (vertical clip y=50..250), Post (full viewport restored)
    REQUIRE(frame.batches.size() == 3);

    CHECK(frame.batches[0].clipRect == UIScissorRect{ 0, 0, 1000, 800 });
    CHECK(frame.batches[0].indexCount == 6);

    CHECK(frame.batches[1].clipRect == UIScissorRect{ 0, 50, 1000, 200 });
    CHECK(frame.batches[1].indexCount == 6);

    CHECK(frame.batches[2].clipRect == UIScissorRect{ 0, 0, 1000, 800 });
    CHECK(frame.batches[2].indexCount == 6);
}

TEST_CASE("UI - Adjacent compatible batch merging vs texture/clip boundaries")
{
    UIContext ctx;
    ctx.SetViewport(800, 600, 800, 600);

    TextureHandle texA;
    texA.value = (1u << 16) | 5u;
    UIImageId imgA = ctx.RegisterTexture(texA, 32, 32);

    UIFrame frame;
    {
        UIBuilder& ui = ctx.BeginLayout();
        {
            auto root = ui.Row("Root", UISizing::Fixed(400.0f, 100.0f));

            // Two adjacent untextured quads in same clip -> merge into 1 batch (12 indices)
            {
                UIContainerDesc a{};
                a.key = "A";
                a.sizing = UISizing::Fixed(40.0f, 40.0f);
                a.backgroundColor = UIColor::RGBA(255, 0, 0, 128);
                auto s = ui.BeginContainer(a);
            }
            {
                UIContainerDesc b{};
                b.key = "B";
                b.sizing = UISizing::Fixed(40.0f, 40.0f);
                b.backgroundColor = UIColor::RGBA(0, 255, 0, 128);
                auto s = ui.BeginContainer(b);
            }

            // Textured image -> separate batch (not sorted!)
            ui.Image({ imgA, UIColor::White() }, UISizing::Fixed(32.0f, 32.0f), "Img");

            // Another untextured quad -> separate batch after image (preserves painter order!)
            {
                UIContainerDesc c{};
                c.key = "C";
                c.sizing = UISizing::Fixed(40.0f, 40.0f);
                c.backgroundColor = UIColor::RGBA(0, 0, 255, 128);
                auto s = ui.BeginContainer(c);
            }
        }
        ctx.EndLayout(frame);
    }

    REQUIRE(frame.batches.size() == 3);
    CHECK(!frame.batches[0].texture.IsValid());
    CHECK(frame.batches[0].indexCount == 12);
    CHECK(frame.batches[1].texture == texA);
    CHECK(frame.batches[1].indexCount == 6);
    CHECK(!frame.batches[2].texture.IsValid());
    CHECK(frame.batches[2].indexCount == 6);
    REQUIRE(frame.referencedTextures.size() == 1);
    CHECK(frame.referencedTextures[0] == texA);
}

TEST_CASE("UI - Rounded rectangles, borders with collapsed interior, betweenChildren, and custom encoder")
{
    UIContext ctx;
    ctx.SetViewport(800, 600, 800, 600);

    UIFrame frame;
    {
        UIBuilder& ui = ctx.BeginLayout();
        {
            auto root = ui.Column("Root", UISizing::Fixed(400.0f, 400.0f), 0);

            // Rounded rect with oversized radii (must clamp and not invert)
            {
                UIContainerDesc rr{};
                rr.key = "Rounded";
                rr.sizing = UISizing::Fixed(40.0f, 20.0f);
                rr.backgroundColor = UIColor::RGBA(100, 150, 200, 255);
                rr.cornerRadius = UICornerRadius::All(50.0f);
                auto s = ui.BeginContainer(rr);
            }

            // Border with collapsed interior (border width 30 on 40x20 box)
            {
                UIContainerDesc br{};
                br.key = "ThickBorder";
                br.sizing = UISizing::Fixed(40.0f, 20.0f);
                br.border = UIBorderConfig::Outside(30, UIColor::RGBA(255, 255, 255, 255));
                auto s = ui.BeginContainer(br);
            }

            // Between-children separators + rounded border
            {
                UIContainerDesc list{};
                list.key = "SepList";
                list.direction = UILayoutDirection::TopToBottom;
                list.sizing = UISizing::Fixed(100.0f, 60.0f);
                list.border = { UIColor::RGBA(200, 200, 200, 255), { 2, 2, 2, 2, 1 } };
                list.cornerRadius = UICornerRadius::All(6.0f);
                auto ls = ui.BeginContainer(list);
                {
                    UIContainerDesc item1{};
                    item1.key = "I1";
                    item1.sizing = UISizing::Fixed(80.0f, 20.0f);
                    auto s1 = ui.BeginContainer(item1);
                }
                {
                    UIContainerDesc item2{};
                    item2.key = "I2";
                    item2.sizing = UISizing::Fixed(80.0f, 20.0f);
                    auto s2 = ui.BeginContainer(item2);
                }
            }

            // Custom geometry encoder with trivially copyable payload
            {
                UIContainerDesc cd{};
                cd.key = "CustomCrosshair";
                cd.sizing = UISizing::Fixed(32.0f, 32.0f);
                CustomLinePayload payload{ 0.0f, 16.0f, 32.0f, 16.0f, 2.0f, UIColor::RGBA(255, 0, 255, 255) };
                ui.Custom(cd, &DrawCustomCrosshair, payload);
            }
        }
        ctx.EndLayout(frame);
    }

    CHECK(ctx.GetErrorCount() == 0);
    CHECK(frame.batches.size() == 1); // All untextured, unclipped -> merged cleanly!
    CHECK(frame.vertices.size() > 12);
    CHECK(frame.indices.size() % 3 == 0);

    for (const UIVertex& v : frame.vertices)
    {
        CHECK(v.x >= -0.01f);
        CHECK(v.x <= 400.01f);
        CHECK(v.y >= -0.01f);
        CHECK(v.y <= 400.01f);
    }
}

TEST_CASE("UI - FreeType UTF-8 Latin, wrapping boundary, steady-state cache, atlas eviction, and capacity failure")
{
    // 1. Steady-state cache hit & UTF-8 accented + invalid sequence handling
    {
        UIContext ctx;
        ctx.SetViewport(800, 600, 800, 600);

        UIFrame frame;
        {
            UIBuilder& ui = ctx.BeginLayout();
            {
                auto root = ui.Column("Root", UISizing::Fixed(240.0f, 300.0f));
                ui.Text("Hello world", { UIColor::White(), UIFontId{0}, 16 });
                ui.Text("Caf\xC3\xA9 r\xC3\xA9sum\xC3\xA9 na\xC3\xAFve \xC3\x85ngstr\xC3\xB6m!", { UIColor::White(), UIFontId{0}, 16 });
                ui.Text("BadUTF8:\xFF\xFE!", { UIColor::White(), UIFontId{0}, 16 });
            }
            ctx.EndLayout(frame);
        }

        CHECK(!frame.batches.empty());
        const UIFontStats afterFirst = ctx.GetFontStats();
        CHECK(afterFirst.atlasPageCount == 1);

        // Second identical frame must have zero cache misses
        {
            UIBuilder& ui = ctx.BeginLayout();
            {
                auto root = ui.Column("Root", UISizing::Fixed(240.0f, 300.0f));
                ui.Text("Hello world", { UIColor::White(), UIFontId{0}, 16 });
                ui.Text("Caf\xC3\xA9 r\xC3\xA9sum\xC3\xA9 na\xC3\xAFve \xC3\x85ngstr\xC3\xB6m!", { UIColor::White(), UIFontId{0}, 16 });
                ui.Text("BadUTF8:\xFF\xFE!", { UIColor::White(), UIFontId{0}, 16 });
            }
            ctx.EndLayout(frame);
        }
        const UIFontStats afterSecond = ctx.GetFontStats();
        CHECK(afterSecond.glyphCacheMisses == afterFirst.glyphCacheMisses);
        CHECK(afterSecond.glyphCacheHits > afterFirst.glyphCacheHits);
    }

    // 2. Exact word-wrapping boundary: narrow container wraps into more glyph quads/lines
    {
        UIContext ctx;
        ctx.SetViewport(800, 600, 800, 600);

        UIFrame wideFrame, narrowFrame;
        {
            UIBuilder& ui = ctx.BeginLayout();
            {
                auto root = ui.Column("Wide", UISizing::Fixed(400.0f, 200.0f));
                ui.Text("Alpha Beta Gamma", { UIColor::White(), UIFontId{0}, 20 });
            }
            ctx.EndLayout(wideFrame);
        }
        {
            UIBuilder& ui = ctx.BeginLayout();
            {
                auto root = ui.Column("Narrow", UISizing::Fixed(70.0f, 200.0f));
                ui.Text("Alpha Beta Gamma", { UIColor::White(), UIFontId{0}, 20 });
            }
            ctx.EndLayout(narrowFrame);
        }

        // Wrapped lines must move "Gamma" to a lower Y coordinate than on wide layout
        float maxYWide = 0.0f, maxYNarrow = 0.0f;
        for (const auto& v : wideFrame.vertices) maxYWide = std::max(maxYWide, v.y);
        for (const auto& v : narrowFrame.vertices) maxYNarrow = std::max(maxYNarrow, v.y);
        CHECK(maxYNarrow > maxYWide + 15.0f);
    }

    // 3. Atlas growth & eviction under tight memory budget across DPI/size changes
    {
        UIConfig cfg{};
        cfg.atlasPageWidth = 128;
        cfg.atlasPageHeight = 128;
        cfg.maxAtlasBytes = 128 * 128 * 4 * 2; // Max 2 pages
        UIContext ctx(cfg);
        ctx.SetViewport(800, 600, 800, 600);

        UIFrame frame;
        const uint16_t sizes[4] = { 24, 34, 44, 54 };
        for (int pass = 0; pass < 8; ++pass)
        {
            const float scale = (pass % 2 == 0) ? 1.0f : 1.5f;
            ctx.SetViewport(800, 600, static_cast<uint32_t>(800 * scale), static_cast<uint32_t>(600 * scale), scale, 1.0f, pass + 1);
            UIBuilder& ui = ctx.BeginLayout();
            {
                auto root = ui.Column("AtlasStress", UISizing::Fixed(600.0f, 400.0f));
                ui.Text("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", { UIColor::White(), UIFontId{0}, sizes[pass % 4] });
            }
            ctx.EndLayout(frame);
        }

        const UIFontStats stats = ctx.GetFontStats();
        CHECK(stats.atlasPageCount <= 2);
        CHECK((stats.atlasEvictions > 0 || stats.atlasExhaustions > 0));
    }

    // 4. Undersized element budget safely skips invalid UI packet
    {
        UIConfig tiny{};
        tiny.maxElements = 8;
        UIContext ctx(tiny);
        ctx.SetViewport(800, 600, 800, 600);

        UIFrame frame;
        {
            UIBuilder& ui = ctx.BeginLayout();
            {
                auto root = ui.Column("Root", UISizing::Fixed(400.0f, 400.0f));
                for (int i = 0; i < 20; ++i)
                {
                    UIContainerDesc item{};
                    item.key = "Item";
                    item.keyIndex = static_cast<uint32_t>(i);
                    item.sizing = UISizing::Fixed(20.0f, 20.0f);
                    item.backgroundColor = UIColor::White();
                    auto s = ui.BeginContainer(item);
                }
            }
            ctx.EndLayout(frame);
        }

        CHECK(ctx.GetLayoutFailureCount() == 1);
        CHECK(frame.batches.empty());
    }
}

TEST_CASE("UI - Button activation edges, drag cancel, swallow release, and fixed ticks")
{
    UIContext ctx;
    ctx.SetViewport(800, 600, 800, 600);
    UIFrame frame;

    auto buildButtonScreen = [&](bool& showModal, bool closeOnPressTest) -> int {
        int activatedCount = 0;
        UIBuilder& ui = ctx.BeginLayout();
        ui.PushScreenScope("ControlsTest");
        {
            UIContainerDesc root{};
            root.key = "Root";
            root.sizing = UISizing::Fixed(800.0f, 600.0f);
            root.padding = UIPadding::All(20);
            root.direction = UILayoutDirection::TopToBottom;
            auto rootScope = ui.BeginContainer(root);

            UIButtonDesc btn{};
            btn.key = "OkBtn";
            btn.label = "OK";
            btn.sizing = UISizing::Fixed(120.0f, 40.0f);
            if (ui.Button(btn))
                ++activatedCount;

            if (showModal)
            {
                UIContainerDesc modal{};
                modal.key = "ConfirmModal";
                modal.modal = true;
                modal.floating.attachTo = UIFloatingAttachTo::Root;
                modal.floating.zIndex = 10;
                modal.floating.offset = { 200.0f, 150.0f };
                modal.sizing = UISizing::Fixed(240.0f, 140.0f);
                modal.padding = UIPadding::All(16);
                modal.backgroundColor = UIColor::RGBA(24, 28, 36, 240);
                auto mScope = ui.BeginContainer(modal);

                UIButtonDesc mbtn{};
                mbtn.key = "ModalClose";
                mbtn.label = "Close";
                mbtn.sizing = UISizing::Fixed(100.0f, 36.0f);
                if (ui.Button(mbtn) || (closeOnPressTest && ui.IsPressed(ui.MakeId("ModalClose"))))
                {
                    ++activatedCount;
                    showModal = false;
                }
            }
        }
        ui.PopScreenScope();
        ctx.EndLayout(frame);
        return activatedCount;
    };

    bool modalOpen = false;
    CHECK(buildButtonScreen(modalOpen, false) == 0);

    // 1. Single-poll press + release over button produces exactly one activation
    MouseMovedEvent moveToBtn(60.0f, 40.0f);
    CHECK_FALSE(ctx.HandleEvent(moveToBtn));
    MouseButtonPressedEvent press0(static_cast<int>(MouseButton::Left));
    CHECK(ctx.HandleEvent(press0));
    CHECK(press0.Handled);
    MouseButtonReleasedEvent release0(static_cast<int>(MouseButton::Left));
    CHECK(ctx.HandleEvent(release0));
    CHECK(release0.Handled);

    CHECK(buildButtonScreen(modalOpen, false) == 1);
    // Subsequent fixed ticks / layout builds without new input do not re-trigger
    for (int tick = 0; tick < 4; ++tick)
        CHECK(buildButtonScreen(modalOpen, false) == 0);

    // 2. Press inside button, drag outside before release -> canceled activation + swallowed release
    MouseMovedEvent moveIn(60.0f, 40.0f);
    ctx.HandleEvent(moveIn);
    MouseButtonPressedEvent pressDrag(static_cast<int>(MouseButton::Left));
    CHECK(ctx.HandleEvent(pressDrag));
    MouseMovedEvent moveOut(500.0f, 500.0f);
    CHECK(ctx.HandleEvent(moveOut)); // pointer captured while pressed
    MouseButtonReleasedEvent releaseOut(static_cast<int>(MouseButton::Left));
    CHECK(ctx.HandleEvent(releaseOut));
    CHECK(releaseOut.Handled);
    CHECK(buildButtonScreen(modalOpen, false) == 0);

    // 3. Modal closes while LMB held -> matching release is swallowed before returning to gameplay
    modalOpen = true;
    CHECK(buildButtonScreen(modalOpen, false) == 0);
    CHECK(ctx.GetActiveModalId().IsValid());

    MouseMovedEvent moveToModalBtn(240.0f, 180.0f);
    ctx.HandleEvent(moveToModalBtn);
    MouseButtonPressedEvent pressModal(static_cast<int>(MouseButton::Left));
    CHECK(ctx.HandleEvent(pressModal));
    CHECK(ctx.WantsMouse());
    // Close modal during press, then publish next frame without modal
    CHECK(buildButtonScreen(modalOpen, true) == 1);
    CHECK_FALSE(modalOpen);
    CHECK(buildButtonScreen(modalOpen, false) == 0);
    CHECK_FALSE(ctx.GetActiveModalId().IsValid());

    // Matching release must still be swallowed so world doesn't receive stray MouseUp
    MouseButtonReleasedEvent releaseAfterClose(static_cast<int>(MouseButton::Left));
    CHECK(ctx.HandleEvent(releaseAfterClose));
    CHECK(releaseAfterClose.Handled);

    // Subsequent fresh click outside UI now passes straight through to gameplay
    MouseMovedEvent moveWorld(700.0f, 500.0f);
    ctx.HandleEvent(moveWorld);
    MouseButtonPressedEvent worldPress(static_cast<int>(MouseButton::Left));
    CHECK_FALSE(ctx.HandleEvent(worldPress));
    CHECK_FALSE(worldPress.Handled);
    MouseButtonReleasedEvent worldRelease(static_cast<int>(MouseButton::Left));
    CHECK_FALSE(ctx.HandleEvent(worldRelease));
}

TEST_CASE("UI - Focus loss, tool capture priority, keyboard nav, and wheel routing")
{
    UIContext ctx;
    ctx.SetViewport(800, 600, 800, 600);
    UIFrame frame;

    bool showModal = true;
    int btnAClicks = 0;
    int btnBClicks = 0;
    bool modalDismissed = false;
    UIElementId focusedIdSeen{};

    auto buildModalAndScroll = [&](bool withScroll) {
        UIBuilder& ui = ctx.BeginLayout();
        ui.PushScreenScope("NavAndScroll");
        {
            if (withScroll)
            {
                UIContainerDesc scroll{};
                scroll.key = "ScrollPane";
                scroll.sizing = UISizing::Fixed(200.0f, 100.0f);
                scroll.clip.vertical = true;
                scroll.direction = UILayoutDirection::TopToBottom;
                scroll.gap = 8;
                auto sc = ui.BeginContainer(scroll);
                for (int i = 0; i < 10; ++i)
                {
                    UIContainerDesc item{};
                    item.key = "ScrollRow";
                    item.keyIndex = static_cast<uint32_t>(i);
                    item.sizing = UISizing::Fixed(180.0f, 36.0f);
                    item.backgroundColor = UIColor::RGBA(50, 60, 80, 255);
                    item.interactive = true;
                    auto row = ui.BeginContainer(item);
                }
            }

            if (showModal)
            {
                UIContainerDesc modal{};
                modal.key = "NavModal";
                modal.modal = true;
                modal.floating.attachTo = UIFloatingAttachTo::Root;
                modal.floating.zIndex = 20;
                modal.floating.offset = { 300.0f, 80.0f };
                modal.direction = UILayoutDirection::TopToBottom;
                modal.gap = 10;
                modal.padding = UIPadding::All(16);
                modal.sizing = UISizing::Fixed(220.0f, 160.0f);
                modal.backgroundColor = UIColor::RGBA(20, 24, 30, 245);
                auto m = ui.BeginContainer(modal);

                if (ui.WasModalDismissed())
                    modalDismissed = true;

                UIButtonDesc a{};
                a.key = "BtnA";
                a.label = "First";
                a.sizing = UISizing::Fixed(140.0f, 36.0f);
                if (ui.Button(a))
                    ++btnAClicks;

                UIButtonDesc b{};
                b.key = "BtnB";
                b.label = "Second";
                b.sizing = UISizing::Fixed(140.0f, 36.0f);
                if (ui.Button(b))
                    ++btnBClicks;

                focusedIdSeen = ctx.GetFocusedId();
            }
        }
        ui.PopScreenScope();
        ctx.EndLayout(frame);
    };

    // Initial layout without focus
    buildModalAndScroll(false);
    const size_t unfocusedIndexCount = frame.indices.size();

    // 1. Focus loss cancels held press before release
    MouseMovedEvent moveA(350.0f, 110.0f);
    ctx.HandleEvent(moveA);
    MouseButtonPressedEvent pressA(static_cast<int>(MouseButton::Left));
    CHECK(ctx.HandleEvent(pressA));
    CHECK(ctx.GetPressedId().IsValid());
    WindowLostFocusEvent lostFocus;
    ctx.HandleEvent(lostFocus);
    CHECK_FALSE(ctx.GetPressedId().IsValid());
    MouseButtonReleasedEvent relAfterLostFocus(static_cast<int>(MouseButton::Left));
    ctx.HandleEvent(relAfterLostFocus);
    buildModalAndScroll(false);
    CHECK(btnAClicks == 0);

    // 2. Tool capture overrides native UI press
    ctx.HandleEvent(moveA);
    MouseButtonPressedEvent pressForToolTest(static_cast<int>(MouseButton::Left));
    CHECK(ctx.HandleEvent(pressForToolTest, false, false));
    CHECK(ctx.GetPressedId().IsValid());
    ctx.NotifyToolCapture(true, true);
    CHECK_FALSE(ctx.GetPressedId().IsValid());
    MouseButtonReleasedEvent relToTool(static_cast<int>(MouseButton::Left));
    CHECK_FALSE(ctx.HandleEvent(relToTool, true, true));
    buildModalAndScroll(false);
    CHECK(btnAClicks == 0);
    ctx.NotifyToolCapture(false, false);

    // 3. Keyboard Tab navigation renders visible focus indicator and activates via Enter
    ctx.RequestFocus({});
    buildModalAndScroll(false);
    CHECK_FALSE(focusedIdSeen.IsValid());

    KeyPressedEvent tabDown(static_cast<int>(KeyCode::Tab), 0);
    KeyReleasedEvent tabUp(static_cast<int>(KeyCode::Tab));
    CHECK(ctx.HandleEvent(tabDown));
    CHECK(ctx.HandleEvent(tabUp));
    CHECK(ctx.GetFocusedId().IsValid());

    // Build layout with focus indicator -> border increases triangle count
    buildModalAndScroll(false);
    CHECK(frame.indices.size() > unfocusedIndexCount);
    const UIElementId firstFocused = ctx.GetFocusedId();

    // Move to second button and back to first using arrows
    KeyPressedEvent downKey(static_cast<int>(KeyCode::Down), 0);
    KeyReleasedEvent downRel(static_cast<int>(KeyCode::Down));
    CHECK(ctx.HandleEvent(downKey));
    CHECK(ctx.HandleEvent(downRel));
    CHECK(ctx.GetFocusedId() != firstFocused);

    KeyPressedEvent upKey(static_cast<int>(KeyCode::Up), 0);
    KeyReleasedEvent upRel(static_cast<int>(KeyCode::Up));
    CHECK(ctx.HandleEvent(upKey));
    CHECK(ctx.HandleEvent(upRel));
    CHECK(ctx.GetFocusedId() == firstFocused);

    // Activate focused BtnA via Space
    KeyPressedEvent spaceDown(static_cast<int>(KeyCode::Space), 0);
    KeyReleasedEvent spaceUp(static_cast<int>(KeyCode::Space));
    CHECK(ctx.HandleEvent(spaceDown));
    CHECK(ctx.HandleEvent(spaceUp));
    buildModalAndScroll(false);
    CHECK(btnAClicks == 1);
    CHECK(btnBClicks == 0);

    // Escape dismisses modal and swallows release
    KeyPressedEvent escDown(static_cast<int>(KeyCode::Escape), 0);
    CHECK(ctx.HandleEvent(escDown));
    buildModalAndScroll(false);
    CHECK(modalDismissed);
    showModal = false;
    buildModalAndScroll(true); // modal closed, scroll container active
    KeyReleasedEvent escUp(static_cast<int>(KeyCode::Escape));
    CHECK(ctx.HandleEvent(escUp)); // matching Escape release swallowed!
    CHECK(escUp.Handled);

    // 4. Wheel routing: wheel inside scroll pane scrolls child downwards & captures event;
    // wheel outside scroll pane passes through to game camera zoom.
    auto findFirstScrollRowY = [&]() -> float {
        for (const auto& r : ctx.GetHitRegions())
        {
            if (r.interactive)
                return r.bounds.y;
        }
        return -9999.0f;
    };

    const float initialRowY = findFirstScrollRowY();
    MouseMovedEvent moveInsideScroll(50.0f, 50.0f);
    ctx.HandleEvent(moveInsideScroll);
    MouseScrolledEvent wheelInside(0.0f, -2.0f);
    CHECK(ctx.HandleEvent(wheelInside));
    CHECK(wheelInside.Handled);

    buildModalAndScroll(true);
    const float scrolledRowY = findFirstScrollRowY();
    CHECK(scrolledRowY < initialRowY);

    MouseMovedEvent moveOutsideScroll(600.0f, 500.0f);
    ctx.HandleEvent(moveOutsideScroll);
    MouseScrolledEvent wheelOutside(0.0f, 1.0f);
    CHECK_FALSE(ctx.HandleEvent(wheelOutside));
    CHECK_FALSE(wheelOutside.Handled);
}
