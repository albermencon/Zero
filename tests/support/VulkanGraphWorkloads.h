#pragma once

#include <Engine/Window.h>
#include <Engine/Graphics/FrameData.h>
#include <Engine/Graphics/RenderInterface.h>
#include <Engine/Scene/SceneManager.h>
#include "Graphics/Renderer/Renderer.h"
#include "RgHistoryComp.spv.h"
#include <algorithm>
#include <bit>
#include <cstring>

namespace Zero::RG::Stress
{
    // Hidden swapchain. Only setup, retirement and explicit verification drain the queue.
    class VulkanFrames {
        Window window{WindowProps("Graph stress", BackendType::Vulkan, 128, 96, false, false, false, false)};
        uint64_t frameIndex = 0;
        PipelineHandle pipeline{};
        struct Push {
            uint32_t depth, previous, output, width, height, valid;
            float inject;
            uint32_t pad;
        };
        static_assert(sizeof(Push) == 32);

        FrameData* begin() {
            renderer.RequestFrame();
            return SceneManager::Get().BuildFrame(frameIndex++, 0.016f);
        }

        void dispatch(FrameData& frame, Image output, float value, Image previous = {}) {
            auto& g = frame.graph;
            auto depth = frame.BeginSceneGraph().depth;
            Push pc{.valid = previous.resource != Invalid, .inject = value};
            Command cmd{.op = Op::Dispatch, .pipeline = pipeline, .constantSize = sizeof(pc)};
            std::memcpy(cmd.constants.data(), &pc, sizeof(pc));
            auto p = g.add("History", cmd);
            auto sample = [&](Image im, uint32_t offset) {
                g.read(p, im, Access::Sample, Stage::Compute);
                g.patch(p, im, Binding::SampledIndex, offset, Stage::Compute);
            };
            sample(depth, offsetof(Push, depth));
            if (pc.valid) sample(previous, offsetof(Push, previous));
            auto next = g.write(p, output, Access::StorageWrite, Load::Discard, Stage::Compute);
            g.patch(p, next, Binding::StorageIndex, offsetof(Push, output), Stage::Compute);
            g.patch(p, next, Binding::Width, offsetof(Push, width), Stage::Compute);
            g.patch(p, next, Binding::Height, offsetof(Push, height), Stage::Compute);
            g.dispatchCovering(p, next, {8, 8, 1});
            g.exportImage(next);
        }

    public:
        Renderer& renderer = Renderer::Get();
        RenderInterface& ri = RenderInterface::Get();
        static constexpr Extent extent{33, 25};

        VulkanFrames() {
            renderer.Init(RHI::API::Vulkan, &window);
            SceneManager::Get().Init();
            if (!ri.SupportsStorageImages() || !ri.SupportsSceneDepthSampling()) return;
            ComputePipelineDesc desc{};
            desc.debugName = "History stress";
            desc.computeShader.spvData = kRgHistoryComp;
            desc.computeShader.spvSize = sizeof(kRgHistoryComp);
            desc.pushConstants.push_back({ShaderStageFlag::Compute, 0, sizeof(Push)});
            pipeline = ri.CreateComputePipeline(desc);
            drain(2);
        }

        ~VulkanFrames() {
            renderer.WaitIdle();
            renderer.Shutdown();
            SceneManager::Get().Shutdown();
        }

        bool ready() const { return ri.IsReady(pipeline); }

        void drain(uint32_t count) {
            for (uint32_t i = 0; i < count; ++i) renderer.SubmitFrame(begin());
            renderer.WaitIdle();
        }

        std::vector<TextureHandle> allocate(uint32_t count) {
            auto desc = ImageDesc::StorageTarget(extent.width, extent.height, PixelFormat::RGBA16_Float);
            desc.usage = desc.usage | ImageUsage::CopySrc;
            std::vector<TextureHandle> images(count);
            for (auto& image : images) image = ri.CreateTexture(desc);
            drain(1);
            return images;
        }

        void release(std::span<const TextureHandle> images) {
            for (auto image : images) ri.DestroyTexture(image);
            drain(2 * MAX_FRAMES_IN_FLIGHT + 1);
        }

        // Slot rotation sees a different size on every reuse for any MAX_FRAMES_IN_FLIGHT.
        uint64_t churn(uint32_t frame, uint32_t count) {
            constexpr Extent sizes[] = {{127, 95}, {257, 129}, {63, 37}, {191, 73}};
            auto size = sizes[frame % (MAX_FRAMES_IN_FLIGHT + 1)];
            auto* f = begin();
            for (uint32_t i = 0; i < count; ++i)
                dispatch(*f, f->graph.image("Scratch", {.extent = size}), float(i + 1));
            renderer.SubmitFrame(f);
            return uint64_t(count) * size.width * size.height * 8;
        }

        void write(std::span<const TextureHandle> images) {
            auto* f = begin();
            uint32_t i = 0;
            for (auto image : images)
                dispatch(*f, f->graph.importTexture(image, Format::RGBA16F, extent, false), float(++i));
            renderer.SubmitFrame(f);
        }

        void history(std::span<const TextureHandle> images, uint32_t index, uint32_t period) {
            auto* f = begin();
            auto next = f->graph.importTexture(images[index % 2], Format::RGBA16F, extent, false);
            auto step = index % period;
            Image prev{};
            if (step) prev = f->graph.importTexture(images[1 - index % 2], Format::RGBA16F, extent);
            // After reset the red channel is 1. Each blend adds exactly one.
            dispatch(*f, next, step ? float(step + 2) : 1.f, prev);
            renderer.SubmitFrame(f);
        }

        bool verify(TextureHandle image, uint32_t expected) {
            std::vector<uint8_t> bytes;
            if (!ri.ReadbackTexture(image, bytes) || bytes.size() != extent.width * extent.height * 8)
                return false;
            // Expected positive integers <= 2048 are exactly representable in binary16.
            const auto red = uint16_t((std::bit_cast<uint32_t>(float(expected)) >> 13) - (112u << 10));
            for (size_t i = 0; i < bytes.size(); i += 8) {
                uint16_t pixel[4];
                std::memcpy(pixel, bytes.data() + i, sizeof(pixel));
                if (pixel[0] != red || pixel[1] != 0x3c00 || pixel[2] != 0x3800 || pixel[3] != 0x3c00)
                    return false;
            }
            return true;
        }

        // One deliberate overflow. It must fall back exactly once and leave all
        // earlier descriptors usable, including after a full retirement cycle.
        bool saturate(bool verifyPixels) {
            auto before = ri.GetRenderGraphStats();
            const auto capacity = before.persistentStorageCapacity;
            if (!capacity) return false;
            auto images = allocate(capacity + 1);
            if (!std::ranges::all_of(images, [&](auto h) { return ri.IsReady(h); })) return false;
            write(images);
            renderer.WaitIdle();
            if (ri.GetRenderGraphStats().fallbackCount != before.fallbackCount + 1) return false;
            write(std::span(images).first(capacity));
            renderer.WaitIdle();
            if (ri.GetRenderGraphStats().fallbackCount != before.fallbackCount + 1) return false;
            if (verifyPixels)
                for (uint32_t i = 0; i < capacity; ++i)
                    if (!verify(images[i], i + 1)) return false;
            release(images);
            auto stats = ri.GetTextureResourceStats();
            return !stats.liveNativeTextures && !stats.retiredPendingFence && !stats.failedRequests;
        }
    };
}
