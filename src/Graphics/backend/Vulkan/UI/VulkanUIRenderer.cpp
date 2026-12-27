#include "pch.h"
#include "Graphics/backend/Vulkan/UI/VulkanUIRenderer.h"
#include "Graphics/backend/Vulkan/Device/VulkanLogicalDevice.h"
#include "Graphics/backend/Vulkan/VMA/VulkanMemoryAllocator.h"
#include "Graphics/backend/Vulkan/Command/VulkanCommandContext.h"
#include "Graphics/backend/Vulkan/Pipeline/VulkanGraphicsPipeline.h"
#include "Graphics/backend/Vulkan/Buffer/VulkanBuffer.h"
#include "Graphics/backend/Vulkan/Texture/VulkanTexture.h"
#include "Graphics/backend/Vulkan/Translator/VulkanTranslator.h"
#include "Graphics/Renderer/RenderInterfaceImpl.h"
#include <Engine/Graphics/PipelineDesc.h>
#include <Engine/Graphics/VertexLayout.h>
#include <Engine/Log.h>
#include "ui_shaders_spv.h"
#include <algorithm>
#include <cstring>

namespace Zero
{
    namespace
    {
        struct UIPushConstants
        {
            float layoutWidth = 1.0f;
            float layoutHeight = 1.0f;
            uint32_t texIsSrgb = 0;
            uint32_t targetIsSrgb = 1;
        };
        static_assert(sizeof(UIPushConstants) == 16);

        [[nodiscard]] PixelFormat FromVkColorFormat(vk::Format fmt) noexcept
        {
            switch (fmt)
            {
            case vk::Format::eB8G8R8A8Srgb:  return PixelFormat::BGRA8_UNorm_sRGB;
            case vk::Format::eB8G8R8A8Unorm: return PixelFormat::BGRA8_UNorm;
            case vk::Format::eR8G8B8A8Srgb:  return PixelFormat::RGBA8_UNorm_sRGB;
            case vk::Format::eR8G8B8A8Unorm: return PixelFormat::RGBA8_UNorm;
            default:                          return PixelFormat::BGRA8_UNorm_sRGB;
            }
        }

        [[nodiscard]] PixelFormat FromVkDepthFormat(vk::Format fmt) noexcept
        {
            switch (fmt)
            {
            case vk::Format::eD32Sfloat:        return PixelFormat::D32_Float;
            case vk::Format::eD24UnormS8Uint:   return PixelFormat::D24_UNorm_S8_UInt;
            case vk::Format::eD32SfloatS8Uint:  return PixelFormat::D32_Float_S8_UInt;
            case vk::Format::eD16Unorm:         return PixelFormat::D16_UNorm;
            default:                             return PixelFormat::Undefined;
            }
        }

        [[nodiscard]] bool IsSrgbVkFormat(vk::Format fmt) noexcept
        {
            return fmt == vk::Format::eB8G8R8A8Srgb ||
                   fmt == vk::Format::eR8G8B8A8Srgb;
        }
    }

    VulkanUIRenderer::FrameStream::FrameStream() = default;
    VulkanUIRenderer::FrameStream::~FrameStream() = default;

    VulkanUIRenderer::VulkanUIRenderer() = default;

    VulkanUIRenderer::~VulkanUIRenderer()
    {
        Shutdown();
    }

    void VulkanUIRenderer::Init(VulkanLogicalDevice* device,
                                VulkanMemory* allocator,
                                VulkanCommandContext* commandContext,
                                vk::Sampler linearClampSampler)
    {
        m_device = device;
        m_allocator = allocator;
        m_commandContext = commandContext;
        m_sampler = linearClampSampler;

        vk::DescriptorPoolSize poolSize{
            vk::DescriptorType::eCombinedImageSampler,
            static_cast<uint32_t>(kMaxDescriptorSets)
        };
        vk::DescriptorPoolCreateInfo poolInfo{};
        poolInfo.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
        poolInfo.maxSets = static_cast<uint32_t>(kMaxDescriptorSets);
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        m_descriptorPool = vk::raii::DescriptorPool(m_device->Get(), poolInfo);

        CreatePermanentWhiteTexture();
    }

    void VulkanUIRenderer::Shutdown()
    {
        m_descriptorCache.clear();
        m_descriptorPool.clear();
        m_pipeline.reset();
        for (auto& fs : m_frameStreams)
        {
            fs.vb.reset();
            fs.ib.reset();
            fs.vbMapped = nullptr;
            fs.ibMapped = nullptr;
            fs.vbCapacityBytes = 0;
            fs.ibCapacityBytes = 0;
        }
        m_whiteTexture.reset();
        m_cachedColorFormat = vk::Format::eUndefined;
        m_cachedDepthFormat = vk::Format::eUndefined;
        m_device = nullptr;
        m_allocator = nullptr;
        m_commandContext = nullptr;
        m_sampler = VK_NULL_HANDLE;
    }

    void VulkanUIRenderer::CreatePermanentWhiteTexture()
    {
        ImageDesc desc = ImageDesc::Texture2D(1, 1, PixelFormat::RGBA8_UNorm);
        desc.debugName = "ZeroUI_White1x1";

        VkImageCreateInfo imageInfo{};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.extent = { 1, 1, 1 };
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;

        VkImage img = VK_NULL_HANDLE;
        VmaAllocation alloc = VK_NULL_HANDLE;
        if (vmaCreateImage(m_allocator->GetAllocator(), &imageInfo, &allocInfo, &img, &alloc, nullptr) != VK_SUCCESS)
        {
            ZERO_CORE_ERROR("VulkanUIRenderer: failed to create permanent white texture");
            return;
        }

        vk::ImageViewCreateInfo viewInfo{};
        viewInfo.image = img;
        viewInfo.viewType = vk::ImageViewType::e2D;
        viewInfo.format = vk::Format::eR8G8B8A8Unorm;
        viewInfo.subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
        vk::raii::ImageView view(m_device->Get(), viewInfo);

        m_whiteTexture = std::make_unique<VulkanTexture>(
            m_allocator,
            img,
            alloc,
            std::move(view),
            vk::Format::eR8G8B8A8Unorm,
            desc,
            0xFFFFFFFFFFFFFF00ull
        );

        // One-time staging upload of [255, 255, 255, 255]
        VkBufferCreateInfo bufInfo{};
        bufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufInfo.size = 4;
        bufInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo stAlloc{};
        stAlloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
        stAlloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VkBuffer stagingBuf = VK_NULL_HANDLE;
        VmaAllocation stagingAlloc = VK_NULL_HANDLE;
        VmaAllocationInfo stInfo{};
        if (vmaCreateBuffer(m_allocator->GetAllocator(), &bufInfo, &stAlloc, &stagingBuf, &stagingAlloc, &stInfo) != VK_SUCCESS)
            return;

        if (stInfo.pMappedData)
        {
            const uint8_t white[4] = { 255, 255, 255, 255 };
            std::memcpy(stInfo.pMappedData, white, 4);
            vmaFlushAllocation(m_allocator->GetAllocator(), stagingAlloc, 0, 4);
        }

        vk::CommandBufferAllocateInfo cmdAlloc{};
        cmdAlloc.commandPool = *m_commandContext->GetCommandPool();
        cmdAlloc.level = vk::CommandBufferLevel::ePrimary;
        cmdAlloc.commandBufferCount = 1;
        vk::raii::CommandBuffers cmds(m_device->Get(), cmdAlloc);
        vk::raii::CommandBuffer& cmd = cmds[0];

        cmd.begin(vk::CommandBufferBeginInfo{ vk::CommandBufferUsageFlagBits::eOneTimeSubmit });

        vk::ImageMemoryBarrier2 toDst{};
        toDst.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
        toDst.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
        toDst.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
        toDst.oldLayout = vk::ImageLayout::eUndefined;
        toDst.newLayout = vk::ImageLayout::eTransferDstOptimal;
        toDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toDst.image = img;
        toDst.subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
        vk::DependencyInfo dep1{};
        dep1.imageMemoryBarrierCount = 1;
        dep1.pImageMemoryBarriers = &toDst;
        cmd.pipelineBarrier2(dep1);

        vk::BufferImageCopy copy{};
        copy.imageSubresource = { vk::ImageAspectFlagBits::eColor, 0, 0, 1 };
        copy.imageExtent = vk::Extent3D{ 1, 1, 1 };
        cmd.copyBufferToImage(stagingBuf, img, vk::ImageLayout::eTransferDstOptimal, copy);

        vk::ImageMemoryBarrier2 toRead{};
        toRead.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
        toRead.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
        toRead.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader;
        toRead.dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead;
        toRead.oldLayout = vk::ImageLayout::eTransferDstOptimal;
        toRead.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
        toRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toRead.image = img;
        toRead.subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
        vk::DependencyInfo dep2{};
        dep2.imageMemoryBarrierCount = 1;
        dep2.pImageMemoryBarriers = &toRead;
        cmd.pipelineBarrier2(dep2);

        cmd.end();

        vk::raii::Fence fence(m_device->Get(), vk::FenceCreateInfo{});
        vk::SubmitInfo submit{};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &*cmd;
        m_device->GetGraphicsQueue().submit(submit, *fence);
        constexpr uint64_t kFenceTimeoutNs = 2'000'000'000ULL;
        const vk::Result waitResult = m_device->Get().waitForFences(*fence, vk::True, kFenceTimeoutNs);
        if (waitResult != vk::Result::eSuccess)
        {
            ZERO_CORE_ERROR("VulkanUIRenderer: white texture upload fence wait failed: {}", vk::to_string(waitResult));
            return;
        }

        vmaDestroyBuffer(m_allocator->GetAllocator(), stagingBuf, stagingAlloc);
        m_whiteTexture->SetLayout(vk::ImageLayout::eShaderReadOnlyOptimal);
    }

    bool VulkanUIRenderer::EnsurePipeline(vk::Format colorFormat, vk::Format depthFormat, SampleCount samples)
    {
        if (m_pipeline &&
            m_cachedColorFormat == colorFormat &&
            m_cachedDepthFormat == depthFormat &&
            m_cachedSamples == samples)
        {
            return true;
        }

        GraphicsPipelineDesc desc{};
        desc.debugName = "ZeroUI_Pipeline";
        desc.shaders.vertex = { nullptr, "main", Detail::kUIVertSpv, sizeof(Detail::kUIVertSpv) };
        desc.shaders.fragment = { nullptr, "main", Detail::kUIFragSpv, sizeof(Detail::kUIFragSpv) };
        desc.vertexLayout = Layouts::Pos2_UV2_Col4;
        desc.topology = PrimitiveTopology::TriangleList;

        desc.rasterizerState.fillMode = FillMode::Solid;
        desc.rasterizerState.cullMode = CullMode::None;
        desc.rasterizerState.frontFace = FrontFace::CounterClockwise;

        desc.depthStencilState = DepthStencilState::Disabled();

        desc.blendState.attachmentCount = 1;
        desc.blendState.attachments[0] = BlendAttachmentState::Premultiplied();

        desc.multisampleState.sampleCount = samples;

        desc.renderTargetLayout.colorCount = 1;
        desc.renderTargetLayout.colorFormats[0] = FromVkColorFormat(colorFormat);
        desc.renderTargetLayout.depthStencilFormat = FromVkDepthFormat(depthFormat);

        desc.bindings.push_back(DescriptorBindingDesc{
            0,
            DescriptorType::CombinedImageSampler,
            ShaderStageFlag::Fragment,
            1
        });
        desc.pushConstants.push_back(PushConstantDesc{
            ShaderStageFlag::Vertex | ShaderStageFlag::Fragment,
            0,
            sizeof(UIPushConstants)
        });

        try
        {
            m_pipeline = std::make_unique<VulkanGraphicsPipeline>(m_device, desc);
            m_cachedColorFormat = colorFormat;
            m_cachedDepthFormat = depthFormat;
            m_cachedSamples = samples;
            return true;
        }
        catch (const std::exception& e)
        {
            ZERO_CORE_ERROR("VulkanUIRenderer: pipeline creation failed: {}", e.what());
            m_pipeline.reset();
            return false;
        }
    }

    bool VulkanUIRenderer::EnsureFrameStreamCapacity(uint32_t frameSlot, size_t requiredVbBytes, size_t requiredIbBytes)
    {
        FrameStream& fs = m_frameStreams[frameSlot];

        auto growBuffer = [&](std::unique_ptr<VulkanBuffer>& buf, void*& mappedPtr, size_t& capacityBytes,
                              size_t requiredBytes, BufferUsage usage, const char* name) -> bool
        {
            if (buf && capacityBytes >= requiredBytes)
                return true;

            const size_t newCapacity = std::max<size_t>(
                usage == BufferUsage::Vertex ? (64 * 1024) : (32 * 1024),
                requiredBytes + (requiredBytes / 2)
            );

            VkBufferCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            info.size = newCapacity;
            info.usage = Vulkan::toVkBufferUsage(usage);
            info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

            VmaAllocationCreateInfo allocInfo{};
            allocInfo.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
            allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;

            VkBuffer rawBuf = VK_NULL_HANDLE;
            VmaAllocation alloc = VK_NULL_HANDLE;
            VmaAllocationInfo vmaInfo{};
            if (vmaCreateBuffer(m_allocator->GetAllocator(), &info, &allocInfo, &rawBuf, &alloc, &vmaInfo) != VK_SUCCESS)
            {
                ZERO_CORE_ERROR("VulkanUIRenderer: failed to grow {} buffer to {} bytes", name, newCapacity);
                return false;
            }

            buf = std::make_unique<VulkanBuffer>(m_allocator, rawBuf, alloc, newCapacity, usage, MemoryDomain::CPUtoGPU);
            mappedPtr = vmaInfo.pMappedData;
            capacityBytes = newCapacity;
            return mappedPtr != nullptr;
        };

        if (!growBuffer(fs.vb, fs.vbMapped, fs.vbCapacityBytes, requiredVbBytes, BufferUsage::Vertex, "UIVertexStream"))
            return false;
        if (!growBuffer(fs.ib, fs.ibMapped, fs.ibCapacityBytes, requiredIbBytes, BufferUsage::Index, "UIIndexStream"))
            return false;
        return true;
    }

    void VulkanUIRenderer::PruneDescriptorCache(uint64_t completedEpoch)
    {
        std::vector<vk::DescriptorSet> toFree;
        for (auto it = m_descriptorCache.begin(); it != m_descriptorCache.end(); )
        {
            if (it->second.lastUsedEpoch <= completedEpoch)
            {
                toFree.push_back(it->second.set);
                it = m_descriptorCache.erase(it);
            }
            else
            {
                ++it;
            }
        }
        if (!toFree.empty())
        {
            vkFreeDescriptorSets(
                *m_device->Get(),
                *m_descriptorPool,
                static_cast<uint32_t>(toFree.size()),
                reinterpret_cast<const VkDescriptorSet*>(toFree.data())
            );
        }
    }

    vk::DescriptorSet VulkanUIRenderer::GetOrCreateDescriptorSet(const VulkanTexture* tex, uint64_t completedEpoch, uint64_t currentEpoch)
    {
        if (!tex || !m_pipeline || !*m_descriptorPool)
            return VK_NULL_HANDLE;

        const DescriptorKey key{ tex->GetVersion(), m_sampler };
        auto it = m_descriptorCache.find(key);
        if (it != m_descriptorCache.end())
        {
            it->second.lastUsedEpoch = currentEpoch;
            return it->second.set;
        }

        if (m_descriptorCache.size() >= kMaxDescriptorSets - 8)
        {
            PruneDescriptorCache(completedEpoch);
            if (m_descriptorCache.size() >= kMaxDescriptorSets)
                return VK_NULL_HANDLE;
        }

        vk::DescriptorSetLayout rawLayout = *m_pipeline->GetDescriptorSetLayout();
        vk::DescriptorSetAllocateInfo allocInfo{};
        allocInfo.descriptorPool = *m_descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &rawLayout;

        vk::DescriptorSet rawSet = VK_NULL_HANDLE;
        VkResult res = vkAllocateDescriptorSets(*m_device->Get(),
                                                reinterpret_cast<const VkDescriptorSetAllocateInfo*>(&allocInfo),
                                                reinterpret_cast<VkDescriptorSet*>(&rawSet));
        if (res != VK_SUCCESS || rawSet == VK_NULL_HANDLE)
            return VK_NULL_HANDLE;

        vk::DescriptorImageInfo imageInfo{};
        imageInfo.sampler = m_sampler;
        imageInfo.imageView = tex->GetImageView();
        imageInfo.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal;

        vk::WriteDescriptorSet write{};
        write.dstSet = rawSet;
        write.dstBinding = 0;
        write.dstArrayElement = 0;
        write.descriptorCount = 1;
        write.descriptorType = vk::DescriptorType::eCombinedImageSampler;
        write.pImageInfo = &imageInfo;

        m_device->Get().updateDescriptorSets(write, nullptr);

        m_descriptorCache.emplace(key, DescriptorEntry{ rawSet, currentEpoch });
        return rawSet;
    }

    void VulkanUIRenderer::Record(vk::raii::CommandBuffer& cmd,
                                  uint32_t frameSlot,
                                  vk::Extent2D swapchainExtent,
                                  vk::Format colorFormat,
                                  vk::Format depthFormat,
                                  const UIFrame& uiFrame,
                                  uint64_t completedGpuEpoch,
                                  uint64_t currentSubmitEpoch)
    {
        if (uiFrame.batches.empty() || uiFrame.vertices.empty() || uiFrame.indices.empty())
            return;

        if (uiFrame.layoutWidth <= 0.0f || uiFrame.layoutHeight <= 0.0f ||
            swapchainExtent.width == 0 || swapchainExtent.height == 0)
            return;

        // Skip stale UI built for a different framebuffer extent
        if (uiFrame.framebufferWidth != swapchainExtent.width ||
            uiFrame.framebufferHeight != swapchainExtent.height)
            return;

        if (!EnsurePipeline(colorFormat, depthFormat, SampleCount::Count1))
            return;

        const size_t vbBytes = uiFrame.vertices.size() * sizeof(UIVertex);
        const size_t ibBytes = uiFrame.indices.size() * sizeof(uint32_t);
        if (!EnsureFrameStreamCapacity(frameSlot, vbBytes, ibBytes))
            return;

        FrameStream& fs = m_frameStreams[frameSlot];
        std::memcpy(fs.vbMapped, uiFrame.vertices.data(), vbBytes);
        std::memcpy(fs.ibMapped, uiFrame.indices.data(), ibBytes);
        vmaFlushAllocation(m_allocator->GetAllocator(), fs.vb->GetAllocation(), 0, vbBytes);
        vmaFlushAllocation(m_allocator->GetAllocator(), fs.ib->GetAllocation(), 0, ibBytes);

        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *m_pipeline->GetPipeline());
        cmd.setViewport(0, vk::Viewport(
            0.0f, 0.0f,
            static_cast<float>(swapchainExtent.width),
            static_cast<float>(swapchainExtent.height),
            0.0f, 1.0f
        ));

        const vk::Buffer vbHandle(fs.vb->GetHandle());
        const vk::Buffer ibHandle(fs.ib->GetHandle());
        cmd.bindVertexBuffers(0, vbHandle, { 0 });
        cmd.bindIndexBuffer(ibHandle, 0, vk::IndexType::eUint32);

        auto& impl = RenderInterfaceImpl::Get();
        const uint32_t targetIsSrgb = IsSrgbVkFormat(colorFormat) ? 1u : 0u;
        vk::DescriptorSet lastBoundSet = VK_NULL_HANDLE;
        uint32_t lastTexIsSrgb = ~0u;

        for (const UIBatch& batch : uiFrame.batches)
        {
            if (batch.indexCount == 0)
                continue;

            const int32_t cx0 = std::max<int32_t>(0, batch.clipRect.x);
            const int32_t cy0 = std::max<int32_t>(0, batch.clipRect.y);
            const int32_t cx1 = std::min<int32_t>(
                static_cast<int32_t>(swapchainExtent.width),
                batch.clipRect.x + static_cast<int32_t>(batch.clipRect.width));
            const int32_t cy1 = std::min<int32_t>(
                static_cast<int32_t>(swapchainExtent.height),
                batch.clipRect.y + static_cast<int32_t>(batch.clipRect.height));

            if (cx1 <= cx0 || cy1 <= cy0)
                continue;

            const VulkanTexture* texToBind = m_whiteTexture.get();
            if (batch.texture.IsValid())
            {
                Texture* rawTex = impl.textureRegistry.GetBackendResource(batch.texture);
                if (rawTex)
                {
                    const auto* vkTex = static_cast<const VulkanTexture*>(rawTex);
                    if (vkTex->IsReadyForSampling() && vkTex->GetViewType() == ImageViewType::View2D)
                        texToBind = vkTex;
                }
            }

            if (!texToBind)
                continue;

            const vk::DescriptorSet set = GetOrCreateDescriptorSet(texToBind, completedGpuEpoch, currentSubmitEpoch);
            if (set == VK_NULL_HANDLE)
                continue;

            if (set != lastBoundSet)
            {
                cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *m_pipeline->GetPipelineLayout(), 0, set, nullptr);
                lastBoundSet = set;
            }

            const uint32_t texIsSrgb = IsSrgbVkFormat(texToBind->GetVkFormat()) ? 1u : 0u;
            if (texIsSrgb != lastTexIsSrgb)
            {
                const UIPushConstants pc{
                    uiFrame.layoutWidth,
                    uiFrame.layoutHeight,
                    texIsSrgb,
                    targetIsSrgb
                };
                cmd.pushConstants(
                    *m_pipeline->GetPipelineLayout(),
                    m_pipeline->GetPushConstantStages(),
                    0,
                    vk::ArrayProxy<const uint8_t>(sizeof(UIPushConstants), reinterpret_cast<const uint8_t*>(&pc))
                );
                lastTexIsSrgb = texIsSrgb;
            }

            cmd.setScissor(0, vk::Rect2D(
                vk::Offset2D{ cx0, cy0 },
                vk::Extent2D{ static_cast<uint32_t>(cx1 - cx0), static_cast<uint32_t>(cy1 - cy0) }
            ));

            cmd.drawIndexed(batch.indexCount, 1, batch.firstIndex, 0, 0);
        }

        // Restore full viewport scissor cleanly before ImGui or subsequent draws
        cmd.setScissor(0, vk::Rect2D(vk::Offset2D{ 0, 0 }, swapchainExtent));
    }
}
