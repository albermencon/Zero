#include <doctest.h>
#include "support/VulkanGraphWorkloads.h"

namespace
{
    using Zero::RG::Stress::VulkanFrames;

    TEST_CASE("Vulkan RenderGraph stress - transient churn, saturation, trim and reuse") {
        VulkanFrames f;
        REQUIRE(f.ready());
        const auto capacity = f.ri.GetRenderGraphStats().transientStoragePerSlot;
        REQUIRE(capacity >= 3);
        uint64_t peak = 0, last = 0;
        for (uint32_t i = 0; i < 48; ++i) {
            last = f.churn(i, 1 + i % 3);
            peak = std::max(peak, last);
        }
        f.renderer.WaitIdle();
        auto stats = f.ri.GetRenderGraphStats();
        CHECK(stats.fallbackCount == 0);
        CHECK(stats.lastTransientBytes == last);
        CHECK(stats.peakTransientBytes == peak);
        CHECK(stats.transientImageAllocations >= 48);
        f.churn(0, capacity + 1);
        f.renderer.WaitIdle();
        CHECK(f.ri.GetRenderGraphStats().fallbackCount == 1);
        f.drain(12);
        const auto trimmed = f.ri.GetRenderGraphStats().transientImageAllocations;
        for (uint32_t i = 0; i < 8; ++i) last = f.churn(0, capacity);
        f.renderer.WaitIdle();
        stats = f.ri.GetRenderGraphStats();
        CHECK(stats.lastTransientBytes == last);
        CHECK(stats.transientImageAllocations == trimmed + capacity * Zero::MAX_FRAMES_IN_FLIGHT);
        CHECK(stats.fallbackCount == 1);
    }

    TEST_CASE("Vulkan RenderGraph stress - persistent descriptor saturation and reuse") {
        VulkanFrames f;
        REQUIRE(f.ready());
        for (int cycle = 0; cycle < 3; ++cycle) {
            CAPTURE(cycle);
            REQUIRE(f.saturate(true));
        }
    }

    TEST_CASE("Vulkan RenderGraph stress - history under backpressure without per-frame waits") {
        VulkanFrames f;
        REQUIRE(f.ready());
        auto images = f.allocate(2);
        REQUIRE(f.ri.IsReady(images[0]));
        REQUIRE(f.ri.IsReady(images[1]));
        constexpr uint32_t period = 97;
        for (uint32_t i = 0; i < 256; ++i) f.history(images, i, period);
        f.renderer.WaitIdle();
        CHECK(f.ri.GetRenderGraphStats().fallbackCount == 0);
        CHECK(f.verify(images[0], 1 + 254 % period));
        CHECK(f.verify(images[1], 1 + 255 % period));
        f.release(images);
    }
}
