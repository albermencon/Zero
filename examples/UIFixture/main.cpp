#include <Engine/UI/UIContext.h>
#include <Engine/UI/UIBuilder.h>
#include <Engine/UI/UIFrame.h>
#include <Engine/Layer.h>
#include <Engine/MouseEvent.h>
#include <cassert>
#include <iostream>

namespace
{
    class FixtureLayer final : public Zero::Layer
    {
    public:
        FixtureLayer() : Zero::Layer("FixtureLayer") {}

        int clicks = 0;

        void OnUIBuild(Zero::UIBuilder& ui) override
        {
            ui.PushScreenScope("Fixture");

            Zero::UIContainerDesc outer{};
            outer.key = "OuterPanel";
            outer.direction = Zero::UILayoutDirection::TopToBottom;
            outer.sizing = Zero::UISizing::Fixed(320.0f, 180.0f);
            outer.padding = Zero::UIPadding::All(16);
            outer.gap = 8;
            outer.backgroundColor = Zero::UIColor::RGBA(24, 30, 44, 220);
            outer.cornerRadius = Zero::UICornerRadius::All(8.0f);
            outer.border = Zero::UIBorderConfig::Outside(2, Zero::UIColor::RGBA(100, 140, 220, 255));

            {
                auto outerScope = ui.BeginContainer(outer);

                {
                    Zero::UIContainerDesc inner{};
                    inner.key = "InnerBar";
                    inner.sizing = { Zero::UISizingAxis::Grow(), Zero::UISizingAxis::Fixed(40.0f) };
                    inner.backgroundColor = Zero::UIColor::RGBA(70, 130, 210, 255);
                    auto innerScope = ui.BeginContainer(inner);
                }

                Zero::UIButtonDesc btn{};
                btn.key = "Increment";
                btn.label = "Increment";
                btn.sizing = Zero::UISizing::Fixed(140.0f, 36.0f);
                if (ui.Button(btn))
                    ++clicks;
            }

            ui.PopScreenScope();
        }
    };
}

int main()
{
    Zero::UIContext ctx;
    FixtureLayer layer;
    Zero::UIFrame frame;

    ctx.SetViewport(1280, 720, 1280, 720, 1.0f, 1.0f, 1);
    {
        Zero::UIBuilder& ui = ctx.BeginLayout();
        layer.OnUIBuild(ui);
        ctx.EndLayout(frame);
    }

    if (ctx.GetErrorCount() != 0 || frame.batches.empty() || frame.vertices.empty() || frame.indices.empty())
    {
        std::cerr << "ZeroUIFixture failed initial layout check\n";
        return 1;
    }

    // Click Increment button inside panel (button starts below inner bar at ~(16..156, 64..100))
    Zero::MouseMovedEvent move(60.0f, 80.0f);
    ctx.HandleEvent(move);
    Zero::MouseButtonPressedEvent down(0);
    Zero::MouseButtonReleasedEvent up(0);
    if (!ctx.HandleEvent(down) || !ctx.HandleEvent(up))
    {
        std::cerr << "ZeroUIFixture failed click routing check\n";
        return 1;
    }
    {
        Zero::UIBuilder& ui = ctx.BeginLayout();
        layer.OnUIBuild(ui);
        ctx.EndLayout(frame);
    }
    if (layer.clicks != 1)
    {
        std::cerr << "ZeroUIFixture expected clicks=1, got " << layer.clicks << "\n";
        return 1;
    }

    // Resize with 1.5x monitor scale
    ctx.SetViewport(1920, 1080, 1920, 1080, 1.5f, 1.0f, 2);
    {
        Zero::UIBuilder& ui = ctx.BeginLayout();
        layer.OnUIBuild(ui);
        ctx.EndLayout(frame);
    }

    if (ctx.GetErrorCount() != 0 || frame.surfaceRevision != 2 || frame.framebufferWidth != 1920 || layer.clicks != 1)
    {
        std::cerr << "ZeroUIFixture failed resize check\n";
        return 1;
    }

    std::cout << "ZeroUIFixture OK: batches=" << frame.batches.size()
              << " vertices=" << frame.vertices.size()
              << " indices=" << frame.indices.size()
              << " clicks=" << layer.clicks << "\n";
    return 0;
}
