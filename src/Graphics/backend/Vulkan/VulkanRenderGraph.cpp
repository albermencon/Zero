#include "pch.h"
#include "VulkanDevice.h"
#include "Buffer/VulkanBuffer.h"
#include "Texture/VulkanTexture.h"
#include "Translator/VulkanTranslator.h"
#include "Graphics/Renderer/RenderInterfaceImpl.h"
#include <Engine/Graphics/FrameData.h>
#include <Engine/Log.h>
#include <algorithm>
#include <array>
#include <cstdio>

namespace Zero
{
    namespace
    {
        using namespace RG;
        using PS = vk::PipelineStageFlagBits2;
        using VA = vk::AccessFlagBits2;
        struct Masks { vk::PipelineStageFlags2 stages; vk::AccessFlags2 access; };
        Masks masks(State s, bool isSrc) {
            Masks m{};
            if (s.stages & bit(Stage::Compute)) m.stages |= PS::eComputeShader;
            if (s.stages & bit(Stage::Vertex)) m.stages |= PS::eVertexShader;
            if (s.stages & bit(Stage::Fragment)) m.stages |= PS::eFragmentShader;
            if (s.stages & bit(Stage::Task)) m.stages |= PS::eTaskShaderEXT;
            if (s.stages & bit(Stage::Mesh)) m.stages |= PS::eMeshShaderEXT;
            auto add=[&](Access a,vk::PipelineStageFlags2 stage,vk::AccessFlags2 access,bool write){
                if(s.accesses & bit(a)) {
                    m.stages |= stage;
                    if (!isSrc || write) m.access |= access;
                }
            };
            add(Access::Sample,{},VA::eShaderSampledRead,false);
            add(Access::StorageRead,{},VA::eShaderStorageRead,false);
            add(Access::StorageWrite,{},VA::eShaderStorageWrite,true);
            add(Access::StorageReadWrite,{},isSrc ? vk::AccessFlags2(VA::eShaderStorageWrite) : (VA::eShaderStorageRead|VA::eShaderStorageWrite),true);
            add(Access::Uniform,{},VA::eUniformRead,false);
            add(Access::Color,PS::eColorAttachmentOutput,isSrc ? vk::AccessFlags2(VA::eColorAttachmentWrite) : (VA::eColorAttachmentRead|VA::eColorAttachmentWrite),true);
            add(Access::DepthWrite,PS::eEarlyFragmentTests|PS::eLateFragmentTests,isSrc ? vk::AccessFlags2(VA::eDepthStencilAttachmentWrite) : (VA::eDepthStencilAttachmentRead|VA::eDepthStencilAttachmentWrite),true);
            add(Access::DepthRead,PS::eEarlyFragmentTests|PS::eLateFragmentTests,VA::eDepthStencilAttachmentRead,false);
            add(Access::Vertex,PS::eVertexInput,VA::eVertexAttributeRead,false);
            add(Access::Index,PS::eVertexInput,VA::eIndexRead,false);
            add(Access::Indirect,PS::eDrawIndirect,VA::eIndirectCommandRead,false);
            add(Access::TransferSrc,PS::eTransfer,VA::eTransferRead,false);
            add(Access::TransferDst,PS::eTransfer,VA::eTransferWrite,true);
            add(Access::HostRead,PS::eHost,VA::eHostRead,false);
            return m;
        }
        vk::ImageLayout imageLayout(Layout l) {
            using L=vk::ImageLayout;
            switch(l) {
            case Layout::Undefined: return L::eUndefined;
            case Layout::Color: return L::eColorAttachmentOptimal;
            case Layout::Depth: return L::eDepthAttachmentOptimal;
            case Layout::DepthReadOnly: return L::eDepthStencilReadOnlyOptimal;
            case Layout::Sampled: return L::eShaderReadOnlyOptimal;
            case Layout::General: return L::eGeneral;
            case Layout::TransferSrc: return L::eTransferSrcOptimal;
            case Layout::TransferDst: return L::eTransferDstOptimal;
            case Layout::Present: return L::ePresentSrcKHR;
            }
            return L::eUndefined;
        }
        Layout fromVkLayout(vk::ImageLayout l) {
            using L=vk::ImageLayout;
            switch(l) {
            case L::eColorAttachmentOptimal: return Layout::Color;
            case L::eDepthAttachmentOptimal: return Layout::Depth;
            case L::eDepthStencilReadOnlyOptimal: return Layout::DepthReadOnly;
            case L::eShaderReadOnlyOptimal: return Layout::Sampled;
            case L::eGeneral: return Layout::General;
            case L::eTransferSrcOptimal: return Layout::TransferSrc;
            case L::eTransferDstOptimal: return Layout::TransferDst;
            case L::ePresentSrcKHR: return Layout::Present;
            default: return Layout::Undefined;
            }
        }
        void finishGraph(FrameData& frame,bool capture) {
            auto& g=frame.graph;
            auto scene=frame.BeginSceneGraph();
            if(!frame.preComputeDispatches.empty() || (frame.gpuDriven.enabled && frame.gpuDriven.countBuffer.IsValid())) {
                auto pre=g.add("Precompute",{.op=Op::LegacyPre},true);
                for(uint32_t i=0;i<pre.index;++i) g.after(g.passAt(i),pre);
            }
            auto tail=g.add("Transparent and UI packets",{.op=Op::DrawList,.first=RHI::RenderPass::Transparent});
            auto color=g.write(tail,scene.color,Access::Color,Load::Preserve);
            g.read(tail,scene.depth,Access::DepthRead);
            auto appendUI=[&](const char* name,Op op) {
                tail=g.add(name,{.op=op});
                color=g.write(tail,color,Access::Color,Load::Preserve);
                g.read(tail,scene.depth,Access::DepthRead);
            };
            if(!frame.ui.batches.empty()) appendUI("Native UI",Op::NativeUI);
#ifdef ZERO_ENABLE_IMGUI_TOOLS
            if(frame.imguiFrame.hasDrawData()) appendUI("ImGui",Op::ImGui);
#endif
            if(!frame.postComputeDispatches.empty()) {
                auto post=g.add("Postcompute",{.op=Op::LegacyPost},true);
                g.after(post,tail); tail=post;
            }
            if(capture) {
                auto p=g.add("Capture",{.op=Op::Capture});
                g.read(p,color,Access::TransferSrc);
                g.after(p,tail);
            }
            g.present(color);
        }
        vk::RenderingAttachmentInfo makeAttachment(const Attachment& a,const std::vector<VulkanDevice::RGPhysical>& resources,bool depth,float depthClear = 1.0f) {
            vk::RenderingAttachmentInfo info{};
            if(a.resource==Invalid) return info;
            info.imageView=resources[a.resource].view;
            info.imageLayout=imageLayout(depth?(a.readOnly?Layout::DepthReadOnly:Layout::Depth):Layout::Color);
            info.loadOp=a.load==Load::Clear ? vk::AttachmentLoadOp::eClear : a.load==Load::Preserve ? vk::AttachmentLoadOp::eLoad : vk::AttachmentLoadOp::eDontCare;
            info.storeOp=a.readOnly ? vk::AttachmentStoreOp::eNone : a.store ? vk::AttachmentStoreOp::eStore : vk::AttachmentStoreOp::eDontCare;
            info.clearValue=depth
                ? vk::ClearValue(vk::ClearDepthStencilValue(depthClear,0))
                : (resources[a.resource].format == vk::Format::eR32Uint
                    ? vk::ClearValue(vk::ClearColorValue(std::array<uint32_t, 4>{0xFFFFFFFFu, 0u, 0u, 0u}))
                    : vk::ClearValue(vk::ClearColorValue(0.45f,0.68f,0.95f,1.f)));
            return info;
        }
        BufferUsage bufferUsage(uint32_t usages) {
            BufferUsage flags=BufferUsage::None;
            for(auto [a,f]:{std::pair{Access::TransferDst,BufferUsage::TransferDst},{Access::TransferSrc,BufferUsage::TransferSrc},
                {Access::Indirect,BufferUsage::Indirect},{Access::Vertex,BufferUsage::Vertex},{Access::Index,BufferUsage::Index},
                {Access::Uniform,BufferUsage::Uniform},{Access::StorageRead,BufferUsage::Storage},
                {Access::StorageWrite,BufferUsage::Storage},{Access::StorageReadWrite,BufferUsage::Storage}})
                if(usages & bit(a)) flags|=f;
            return flags;
        }
        template<typename Key>
        const State* findFlatState(const std::vector<std::pair<Key, State>>& map, Key key) noexcept {
            for (const auto& entry : map)
                if (entry.first == key) return &entry.second;
            return nullptr;
        }
        template<typename Key>
        State& getOrAddFlatState(std::vector<std::pair<Key, State>>& map, Key key) {
            for (auto& entry : map)
                if (entry.first == key) return entry.second;
            map.emplace_back(key, State{});
            return map.back().second;
        }
        template<typename T>
        bool containsLinear(const std::vector<T>& vec, const T& value) noexcept {
            return std::ranges::find(vec, value) != vec.end();
        }
        template<typename T>
        void insertUniqueLinear(std::vector<T>& vec, const T& value) {
            if (!containsLinear(vec, value))
                vec.push_back(value);
        }
    }

    void VulkanDevice::recordGraphBarriers(vk::raii::CommandBuffer& cmd, const RG::Step& step) {
        using namespace RG;
        m_rgScratchImageBarriers.clear();
        m_rgScratchBufferBarriers.clear();
        for (const auto& b : step.barriers) {
            auto& p = m_rgScratchPhysical[b.resource];
            auto src = masks(b.before, true), dst = masks(b.after, false);
            if (p.image) {
                if (b.before.layout == Layout::Undefined && b.after.layout == Layout::Color)
                    src.stages |= PS::eColorAttachmentOutput;
                m_rgScratchImageBarriers.push_back(vk::ImageMemoryBarrier2{
                    src.stages, src.access, dst.stages, dst.access,
                    imageLayout(b.before.layout), imageLayout(b.after.layout),
                    VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, p.image,
                    {p.format == vk::Format::eD32Sfloat ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor,
                     0, p.texture ? p.texture->GetMipLevels() : 1u,
                     0, p.texture ? p.texture->GetArrayLayers() : 1u}
                });
            } else {
                m_rgScratchBufferBarriers.emplace_back(
                    src.stages, src.access, dst.stages, dst.access,
                    VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                    p.buffer->GetHandle(), 0, VK_WHOLE_SIZE
                );
            }
        }
        if (!m_rgScratchImageBarriers.empty() || !m_rgScratchBufferBarriers.empty()) {
            vk::DependencyInfo info{};
            info.setImageMemoryBarriers(m_rgScratchImageBarriers).setBufferMemoryBarriers(m_rgScratchBufferBarriers);
            cmd.pipelineBarrier2(info);
        }
    }

    void VulkanDevice::recordCommandBuffer(uint32_t imageIndex,FrameData* input) {
        using namespace RG;
        ++m_graphFrameCounter;
        m_nextBufferStates.clear();
        m_nextTextureStates.clear();
        m_nextTextureLayouts.clear();
        FrameData empty;
        auto* frame=input?input:&empty;
        m_frameFailureSnapshot = {};
        m_frameFailureSnapshot.drawPacketCount = frame->drawPackets.size();
        auto extent=m_swapchain.GetExtent();
        const bool captureReady = prepareCapture();
        finishGraph(*frame, captureReady);
        auto& impl=RenderInterfaceImpl::Get();
        if (m_textureStates.size() > 64) {
            for (auto it = m_textureStates.begin(); it != m_textureStates.end();) {
                if (impl.textureRegistry.GetState(TextureHandle{it->first}) != ResourceState::Ready)
                    it = m_textureStates.erase(it);
                else ++it;
            }
        }
        // The transfer prologue consumes submitted states before it produces
        // the initial states used by graph compilation, even on a fallback frame.
        for (const auto& copy : m_pendingBufferCopies) {
            if (copy.srcBuffer != m_stagingBuffer)
                getOrAddFlatState(m_nextBufferStates, copy.srcBuffer).accesses |= bit(Access::TransferSrc);
            getOrAddFlatState(m_nextBufferStates, copy.dstBuffer).accesses |= bit(Access::TransferDst);
        }
        auto& beforeTransfers = m_rgScratchBeforeTransfers;
        beforeTransfers.clear();
        for (auto& [buffer, transfer] : m_nextBufferStates) {
            transfer.stages = bit(Stage::Fixed);
            auto prior = m_bufferStates.find(buffer);
            if (prior == m_bufferStates.end()) continue;
            const auto& previous = prior->second.state;
            const auto src = masks(previous, true);
            const auto dst = masks(transfer, false);
            const bool overwrite = (transfer.accesses & bit(Access::TransferDst)) != 0;
            if (src.stages && (overwrite || src.access)) {
                beforeTransfers.emplace_back(src.stages, src.access, dst.stages, dst.access,
                    VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, buffer, 0, VK_WHOLE_SIZE);
            }
            if (!overwrite) {
                transfer.accesses |= previous.accesses;
                transfer.stages |= previous.stages;
                transfer.visibleReads = previous.visibleReads;
            }
        }
        auto& graphSyncedBuffers = m_rgScratchSyncedBuffers;
        auto& uploadedImages = m_rgScratchUploadedImages;
        uploadedImages.clear();
        for (const auto& upload : m_pendingImageUploads) insertUniqueLinear(uploadedImages, upload.texture);

        auto& physical = m_rgScratchPhysical;
        auto& commands = m_rgScratchCommands;
        auto& initial = m_rgScratchInitialStates;
        auto& plan = m_rgScratchPlan;
        uint64_t transientBytes = 0;
        auto& pool=m_graphTargets[currentFrame];
        auto& bufferPool=m_graphBuffers[currentFrame];
        // Only this slot's retired allocations may be changed after BeginFrame.
        auto prepare=[&]() -> bool {
            auto fail=[&](std::string_view a, std::string_view b = {}) -> bool {
                plan.error.assign(a);
                plan.error.append(b);
                return false;
            };
            graphSyncedBuffers.clear();
            transientBytes = 0;
            auto& g=frame->graph;
            const auto resources = g.activeResources();
            const auto nodes = g.activeNodes();
            initial.assign(resources.size(), {});
            for(uint32_t r=0;r<initial.size();++r) {
                auto& d=resources[r].desc;
                if(d.source==Source::SceneDepth) { initial[r]=m_depthState; initial[r].layout=Layout::Undefined; }
                // Pooled color targets use storage-capable views registered in GENERAL,
                // including frames where they are only rendered to and sampled.
                if (d.kind == Kind::Image && d.source == Source::Transient &&
                    (d.format == Format::RGBA16F || d.format == Format::R11G11B10F || d.format == Format::R8UNorm || d.format == Format::RG8UNorm))
                    initial[r].sampleInGeneral = true;
                if(d.kind==Kind::Buffer && d.source==Source::External) {
                    auto* b = static_cast<VulkanBuffer*>(impl.bufferRegistry.GetBackendResource(BufferHandle{d.handle}));
                    if (!b) continue;
                    if (const auto* next = findFlatState(m_nextBufferStates, b->GetHandle()))
                        initial[r] = *next;
                    else if (auto it = m_bufferStates.find(b->GetHandle()); it != m_bufferStates.end())
                        initial[r] = it->second.state;
                }
                if(d.kind==Kind::Image && d.source==Source::External) {
                    auto* tex = static_cast<VulkanTexture*>(impl.textureRegistry.GetBackendResource(TextureHandle{d.handle}));
                    if (!tex) continue;
                    const bool storage = hasUsage(tex->GetUsage(), ImageUsage::Storage);
                    if (containsLinear(uploadedImages, tex))
                        initial[r].layout = storage ? Layout::General : Layout::Sampled;
                    else if (auto it = m_textureStates.find(d.handle); it != m_textureStates.end())
                        initial[r] = it->second;
                    else
                        initial[r].layout = fromVkLayout(tex->GetLayout());
                    initial[r].sampleInGeneral = storage;
                }
            }
            if (!g.compileInto(extent.width, extent.height, initial, plan))
                return false;
            physical.assign(initial.size(),{});
            commands.clear();
            for(auto& n:nodes) commands.push_back(n.command);
            uint32_t targets=0,buffers=0;
            uint64_t bytes=0;
            const uint32_t perSlot=m_transientStoragePerSlot;
            for(uint32_t r=0;r<initial.size();++r) {
                auto& p=physical[r]; auto& d=resources[r].desc; auto& life=plan.lifetimes[r];
                if(life.first==Invalid) continue;
                if(d.kind==Kind::Buffer) {
                    auto usage=bufferUsage(life.usages);
                    if(d.source==Source::External) {
                        p.buffer=static_cast<VulkanBuffer*>(impl.bufferRegistry.GetBackendResource(BufferHandle{d.handle}));
                        if (p.buffer && findFlatState(m_nextBufferStates, p.buffer->GetHandle()))
                            insertUniqueLinear(graphSyncedBuffers, p.buffer->GetHandle());
                    } else {
                        if(d.bytes>256ull*1024*1024-bytes) return fail("transient memory budget exceeded");
                        bytes+=d.bytes;
                        if(bufferPool.size()==buffers) bufferPool.emplace_back();
                        auto& entry=bufferPool[buffers++];
                        usage|=BufferUsage::ShaderDeviceAddress;
                        if(entry.buffer && (entry.buffer->GetSize()!=d.bytes || entry.buffer->GetUsage()!=usage)) {DestroyBuffer(entry.buffer); entry.buffer=nullptr;}
                        if(!entry.buffer) entry.buffer=static_cast<VulkanBuffer*>(CreateBuffer({.size=d.bytes,.usage=usage}));
                        entry.lastUsedFrame = m_graphFrameCounter;
                        p.buffer=entry.buffer;
                    }
                    if(!p.buffer || (p.buffer->GetUsage() & usage)!=usage || (d.bytes && p.buffer->GetSize()!=d.bytes))
                        return fail(resources[r].name, ": unavailable or incompatible buffer");
                } else if(d.source==Source::Swapchain) {
                    p.image=m_swapchain.GetImages()[imageIndex]; p.view=*m_swapchain.GetImageViews()[imageIndex]; p.format=m_swapchain.GetFormat();
                } else if(d.source==Source::SceneDepth) {
                    if((life.usages & bit(Access::Sample)) && !m_depthSampleable) return fail("scene depth sampling unavailable");
                    p.image=m_depthImage; p.view=*m_depthImageView; p.format=m_depthFormat; p.sampled=m_bindlessCapacity-1;
                } else if(d.source==Source::External) {
                    auto* tex = static_cast<VulkanTexture*>(impl.textureRegistry.GetBackendResource(TextureHandle{d.handle}));
                    if (!tex || tex->GetWidth() != life.width || tex->GetHeight() != life.height)
                        return fail(resources[r].name, ": unavailable or incompatible external texture");
                    p.texture = tex;
                    p.image = tex->GetHandle();
                    p.view = tex->GetImageView();
                    p.format = tex->GetVkFormat();
                    p.sampled = TextureHandle{d.handle}.GetIndex();
                    if (auto it = m_persistentStorageSlots.find(tex); it != m_persistentStorageSlots.end() && !it->second.empty())
                        p.storage = it->second[0];
                    const uint32_t storageMask = bit(Access::StorageRead) | bit(Access::StorageWrite) | bit(Access::StorageReadWrite);
                    if ((life.usages & storageMask) && p.storage == Invalid)
                        return fail(resources[r].name, ": persistent storage descriptor unavailable");
                } else if(d.source==Source::Transient) {
                    const bool isR32UInt = (d.format == Format::R32UInt);
                    const bool isR11G11B10F = (d.format == Format::R11G11B10F);
                    const bool isR8UNorm = (d.format == Format::R8UNorm);
                    const bool isRG8UNorm = (d.format == Format::RG8UNorm);
                    if(targets>=perSlot || (d.format!=Format::RGBA16F && !isR32UInt && !isR11G11B10F && !isR8UNorm && !isRG8UNorm)) return fail("transient image format or descriptor capacity unavailable");
                    const bool needsStorage = !isR32UInt && (life.usages & (bit(Access::StorageRead) | bit(Access::StorageWrite) | bit(Access::StorageReadWrite))) != 0;
                    PixelFormat resolvedFormat = PixelFormat::RGBA16_Float;
                    bool useStorage = !isR32UInt;
                    if (isR32UInt) {
                        resolvedFormat = PixelFormat::R32_UInt;
                    } else if (isR11G11B10F) {
                        const auto r11Features = m_physicaldevice.Get().getFormatProperties(vk::Format::eB10G11R11UfloatPack32).optimalTilingFeatures;
                        const bool supportsR11Storage = (r11Features & vk::FormatFeatureFlagBits::eStorageImage) == vk::FormatFeatureFlagBits::eStorageImage;
                        if (SupportsFormatForHdrColor(PixelFormat::R11G11B10_Float) && (!needsStorage || supportsR11Storage)) {
                            resolvedFormat = PixelFormat::R11G11B10_Float;
                            useStorage = needsStorage || supportsR11Storage;
                        }
                    } else if (isR8UNorm || isRG8UNorm) {
                        const PixelFormat candidate = isR8UNorm ? PixelFormat::R8_UNorm : PixelFormat::RG8_UNorm;
                        const auto candidateFeatures = m_physicaldevice.Get().getFormatProperties(Vulkan::toVkFormat(candidate)).optimalTilingFeatures;
                        const bool supportsStorage = (candidateFeatures & vk::FormatFeatureFlagBits::eStorageImage) == vk::FormatFeatureFlagBits::eStorageImage;
                        const vk::FormatFeatureFlags needed = (needsStorage || supportsStorage)
                            ? (vk::FormatFeatureFlagBits::eStorageImage | vk::FormatFeatureFlagBits::eSampledImageFilterLinear)
                            : (vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eColorAttachmentBlend | vk::FormatFeatureFlagBits::eSampledImageFilterLinear);
                        const vk::FormatFeatureFlags colorFlags = (life.usages & bit(Access::Color))
                            ? (vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eColorAttachmentBlend)
                            : vk::FormatFeatureFlags{};
                        if ((candidateFeatures & (needed | colorFlags)) == (needed | colorFlags)) {
                            resolvedFormat = candidate;
                            useStorage = needsStorage || supportsStorage;
                        }
                    }
                    uint64_t bpp = 4ull;
                    if (resolvedFormat == PixelFormat::RGBA16_Float) bpp = 8ull;
                    else if (resolvedFormat == PixelFormat::R8_UNorm) bpp = 1ull;
                    else if (resolvedFormat == PixelFormat::RG8_UNorm) bpp = 2ull;
                    const vk::Format expectedVkFormat = Vulkan::toVkFormat(resolvedFormat);
                    uint64_t pixels=uint64_t(life.width)*life.height;
                    if(pixels>(256ull*1024*1024-bytes)/bpp) return fail("transient memory budget exceeded");
                    bytes+=pixels*bpp;
                    if(pool.size()==targets) pool.emplace_back();
                    auto& target=pool[targets];
                    if(target.texture && (target.texture->GetWidth()!=life.width || target.texture->GetHeight()!=life.height || target.usages!=life.usages || target.texture->GetVkFormat()!=expectedVkFormat)) {
                        DestroyTexture(target.texture); target.texture=nullptr;
                    }
                    uint32_t slot=currentFrame*perSlot+targets++;
                    p.storage=useStorage ? slot : Invalid; p.sampled=GetBindlessCapacity()+slot;
                    if(!target.texture) {
                        auto features=m_physicaldevice.Get().getFormatProperties(expectedVkFormat).optimalTilingFeatures;
                        ImageDesc desc{};
                        vk::FormatFeatureFlags required{};
                        if(isR32UInt) {
                            desc=ImageDesc::ColorTarget(life.width,life.height,PixelFormat::R32_UInt);
                            required=vk::FormatFeatureFlagBits::eColorAttachment|vk::FormatFeatureFlagBits::eSampledImage;
                        } else if (useStorage) {
                            desc=ImageDesc::StorageTarget(life.width,life.height,resolvedFormat);
                            required=vk::FormatFeatureFlagBits::eStorageImage|vk::FormatFeatureFlagBits::eSampledImageFilterLinear;
                            if(life.usages & bit(Access::Color)) {
                                desc.usage=desc.usage | ImageUsage::ColorAttachment;
                                required |= vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eColorAttachmentBlend;
                            }
                        } else {
                            desc=ImageDesc::ColorTarget(life.width,life.height,resolvedFormat);
                            required=vk::FormatFeatureFlagBits::eColorAttachment | vk::FormatFeatureFlagBits::eColorAttachmentBlend | vk::FormatFeatureFlagBits::eSampledImageFilterLinear;
                        }
                        if(life.usages & bit(Access::TransferSrc)) desc.usage=desc.usage | ImageUsage::CopySrc;
                        if((features & required)!=required) {
                            const char* msg = "RGBA16F filtered storage unavailable";
                            if (isR32UInt) msg = "R32_UINT render target unavailable";
                            else if (resolvedFormat == PixelFormat::R11G11B10_Float) msg = "R11G11B10F target unavailable";
                            else if (resolvedFormat == PixelFormat::R8_UNorm) msg = "R8_UNORM target unavailable";
                            else if (resolvedFormat == PixelFormat::RG8_UNorm) msg = "RG8_UNORM target unavailable";
                            return fail(msg);
                        }
                        target.texture=static_cast<VulkanTexture*>(CreateTexture(desc));
                        if(!target.texture) return fail("transient image allocation failed");
                        impl.rgTransientImageAllocations.fetch_add(1, std::memory_order_relaxed);
                        target.usages=life.usages;
                        if(isR32UInt) {
                            vk::DescriptorImageInfo image{nullptr,target.texture->GetImageView(),vk::ImageLayout::eShaderReadOnlyOptimal};
                            vk::WriteDescriptorSet write{*m_bindlessDescriptorSet,0,p.sampled,1,vk::DescriptorType::eSampledImage,&image};
                            m_device.Get().updateDescriptorSets(write,nullptr);
                        } else if (useStorage) {
                            vk::DescriptorImageInfo image{nullptr,target.texture->GetImageView(),vk::ImageLayout::eGeneral};
                            vk::WriteDescriptorSet writes[]={
                                {*m_bindlessDescriptorSet,0,p.sampled,1,vk::DescriptorType::eSampledImage,&image},
                                {*m_bindlessDescriptorSet,3,p.storage,1,vk::DescriptorType::eStorageImage,&image}};
                            m_device.Get().updateDescriptorSets(writes,nullptr);
                        } else {
                            vk::DescriptorImageInfo image{nullptr,target.texture->GetImageView(),vk::ImageLayout::eGeneral};
                            vk::WriteDescriptorSet write{*m_bindlessDescriptorSet,0,p.sampled,1,vk::DescriptorType::eSampledImage,&image};
                            m_device.Get().updateDescriptorSets(write,nullptr);
                        }
                    }
                    target.lastUsedFrame = m_graphFrameCounter;
                    p.texture=target.texture; p.image=target.texture->GetHandle(); p.view=target.texture->GetImageView(); p.format=target.texture->GetVkFormat();
                } else return fail("unsupported image import");
            }
            transientBytes = bytes;
            constexpr uint64_t kIdleTrimFrames = 8;
            for (size_t i = targets; i < pool.size(); ++i) {
                if (pool[i].texture && m_graphFrameCounter > pool[i].lastUsedFrame + kIdleTrimFrames) {
                    DestroyTexture(pool[i].texture);
                    pool[i].texture = nullptr;
                    pool[i].usages = 0;
                }
            }
            while (pool.size() > targets && pool.back().texture == nullptr) {
                pool.pop_back();
            }
            for (size_t i = buffers; i < bufferPool.size(); ) {
                if (m_graphFrameCounter > bufferPool[i].lastUsedFrame + kIdleTrimFrames) {
                    if (bufferPool[i].buffer)
                        DestroyBuffer(bufferPool[i].buffer);
                    if (i + 1 < bufferPool.size())
                        bufferPool[i] = bufferPool.back();
                    bufferPool.pop_back();
                } else {
                    ++i;
                }
            }
            for(const auto& step:plan.steps) for(auto id:step.passes) {
                const auto& node=nodes[id]; auto& c=commands[id];
                if (c.op == Op::Capture && !captureReady)
                    return fail(node.name, ": capture requires an armed readback buffer");
                auto compatible=[&](VulkanGraphicsPipeline* pipe){
                    return pipe->compatible(step.color.resource==Invalid ? vk::Format::eUndefined : physical[step.color.resource].format,
                        step.depth.resource==Invalid ? vk::Format::eUndefined : physical[step.depth.resource].format,step.depth.readOnly);
                };
                if(c.op==Op::DrawList) {
                    for(auto& packet:frame->drawPackets) {
                        auto list=RHI::GetRenderPassFromSortKey(packet.sortKey);
                        if(list<c.first || list>c.last) continue;
                        auto* pipe=impl.pipelineRegistry.GetBackendResourceByIndex(RHI::GetPipelineIdFromSortKey(packet.sortKey));
                        if(pipe && !pipe->IsCompute() && !compatible(static_cast<VulkanGraphicsPipeline*>(pipe))) return fail("incompatible draw pipeline in ", node.name);
                    }
                }
                if(c.op==Op::FullscreenTriangle || c.op==Op::Dispatch) {
                    auto* pipe=impl.pipelineRegistry.GetBackendResource(c.pipeline);
                    if(!pipe || pipe->IsCompute()!=(c.op==Op::Dispatch)) return fail(node.name, ": unavailable pipeline");
                    if(c.constantSize>c.constants.size()) return fail(node.name, ": push constant size exceeds command buffer");
                    if(pipe->IsCompute()) {
                        if(static_cast<VulkanComputePipeline*>(pipe)->GetPushConstantSize()<c.constantSize) return fail(node.name, ": compute layout mismatch");
                    } else {
                        auto* gp=static_cast<VulkanGraphicsPipeline*>(pipe);
                        if(!compatible(gp) || gp->GetPushConstantSize()<c.constantSize) return fail(node.name, ": graphics layout mismatch");
                        for(auto& patch:node.patches) {
                            vk::ShaderStageFlagBits stage{};
                            switch(patch.stage) {
                            case Stage::Vertex:   stage = vk::ShaderStageFlagBits::eVertex; break;
                            case Stage::Fragment: stage = vk::ShaderStageFlagBits::eFragment; break;
                            case Stage::Task:     stage = vk::ShaderStageFlagBits::eTaskEXT; break;
                            case Stage::Mesh:     stage = vk::ShaderStageFlagBits::eMeshEXT; break;
                            default:              return fail(node.name, ": unsupported push constant stage");
                            }
                            if(!(gp->GetPushConstantStages() & stage)) return fail(node.name, ": unavailable push constant stage");
                        }
                    }
                    for(auto& patch:node.patches) {
                        const uint32_t patchSize = (patch.binding == Binding::Address)
                            ? static_cast<uint32_t>(sizeof(uint64_t))
                            : static_cast<uint32_t>(sizeof(uint32_t));
                        if(patch.offset > c.constantSize || patchSize > c.constantSize - patch.offset) {
                            char msg[96];
                            std::snprintf(msg, sizeof(msg), ": push constant patch out of bounds (offset=%u size=%u limit=%u)",
                                          patch.offset, patchSize, c.constantSize);
                            return fail(node.name, msg);
                        }
                        if(patch.value.resource >= physical.size() || patch.value.resource >= plan.lifetimes.size())
                            return fail(node.name, ": push constant patch resource out of bounds");
                        auto& p=physical[patch.value.resource]; auto& l=plan.lifetimes[patch.value.resource];
                        uint32_t value=0;
                        switch(patch.binding) {
                        case Binding::Address: {
                            if(!p.buffer) return fail(node.name, ": missing buffer for device address");
                            auto addr=p.buffer->GetDeviceAddress();
                            if(!addr) return fail(node.name, ": missing device address");
                            if(patch.addressOffset > p.buffer->GetSize())
                                return fail(node.name, ": device address offset out of bounds");
                            addr += patch.addressOffset;
                            std::memcpy(c.constants.data()+patch.offset,&addr,sizeof(addr)); continue;
                        }
                        case Binding::SampledIndex: value=p.sampled; break;
                        case Binding::StorageIndex: value=p.storage; break;
                        case Binding::Width: value=l.width; break;
                        case Binding::Height: value=l.height; break;
                        }
                        if(value==Invalid) return fail(node.name, ": missing descriptor");
                        std::memcpy(c.constants.data()+patch.offset,&value,sizeof(value));
                    }
                    if(c.covering.resource!=Invalid) {
                        auto& life=plan.lifetimes[c.covering.resource];
                        c.groups={1+(life.width-1)/c.localSize[0],1+(life.height-1)/c.localSize[1],1};
                    }
                }
                if(c.op==Op::FillBuffer && (node.uses.size()!=1 || node.uses[0].access!=Access::TransferDst ||
                    !physical[node.uses[0].value.resource].buffer)) return fail(node.name, ": invalid fill");
                if(c.op==Op::Copy) {
                    if(node.uses.size()!=2 || node.uses[0].access!=Access::TransferSrc || node.uses[1].access!=Access::TransferDst) return fail(node.name, ": invalid copy");
                    auto* src=physical[node.uses[0].value.resource].buffer; auto* dst=physical[node.uses[1].value.resource].buffer;
                    if(!src || !dst || src->GetSize()!=dst->GetSize()) return fail(node.name, ": incompatible copy");
                }
            }
            return true;
        };
        if(!prepare()) {
            std::string error = std::move(plan.error);
            ZERO_CORE_ERROR("Render graph rejected: {}", error);
            impl.rgFallbackCount.fetch_add(1, std::memory_order_relaxed);
            // A rejected frame must not redirect its capture to a later submission.
            m_captureBuffer.armed = false;
            empty.Clear(); frame=&empty;
            finishGraph(empty,false);
            if(!prepare()) {
                std::string fallback = std::move(plan.error);
                throw std::runtime_error(fallback);
            }
        }
        uint32_t totalScopes = 0, totalBarriers = static_cast<uint32_t>(beforeTransfers.size());
        for (const auto& s : plan.steps) {
            if (s.rendering) ++totalScopes;
            totalBarriers += static_cast<uint32_t>(s.barriers.size());
        }
        impl.rgLastScopeCount.store(totalScopes, std::memory_order_relaxed);
        impl.rgLastBarrierCount.store(totalBarriers, std::memory_order_relaxed);
        impl.rgLastTransientBytes.store(transientBytes, std::memory_order_relaxed);
        m_frameFailureSnapshot.drawPacketCount = frame->drawPackets.size();
        m_frameFailureSnapshot.graphStepCount = plan.steps.size();
        m_frameFailureSnapshot.transientBytes = transientBytes;
        uint64_t peak = impl.rgPeakTransientBytes.load(std::memory_order_relaxed);
        while (transientBytes > peak && !impl.rgPeakTransientBytes.compare_exchange_weak(peak, transientBytes, std::memory_order_relaxed)) {}

        m_recordedCapture=false;
        auto& cmd=m_commandcontext.GetCommandBuffers()[currentFrame];
        cmd.begin(vk::CommandBufferBeginInfo{});
#ifdef ZERO_ENABLE_PROFILING
        const bool gpuProfilerEnabled = m_gpuProfiler.IsEnabled();
        if (gpuProfilerEnabled)
        {
            m_gpuProfiler.BeginCommandBuffer(currentFrame,cmd);
            m_gpuProfiler.BeginZone(currentFrame,cmd,"GPU::Frame");
        }
#endif
        if (!beforeTransfers.empty())
            cmd.pipelineBarrier2(vk::DependencyInfo{}.setBufferMemoryBarriers(beforeTransfers));
        recordPendingTransfers(cmd, graphSyncedBuffers);
        auto& graph=frame->graph;
        uint32_t scopeIndex = 0;
        ComputeBindState computeState{};
#ifdef ZERO_ENABLE_PROFILING
        uint32_t coalescedPipelineId = ~0u;
        uint16_t coalescedCount = 0;
        const char* coalescedName = nullptr;
        auto flushCoalescedZone = [&]() {
            if (coalescedPipelineId == ~0u)
                return;
            if (gpuProfilerEnabled)
            {
                char label[48]{};
                if (coalescedCount > 1)
                    std::snprintf(label, sizeof(label), "%s (x%u)", coalescedName ? coalescedName : "Compute", static_cast<unsigned>(coalescedCount));
                else
                    std::snprintf(label, sizeof(label), "%s", coalescedName ? coalescedName : "Compute");
                m_gpuProfiler.UpdateOpenZoneMeta(currentFrame, coalescedCount, label);
                m_gpuProfiler.EndZone(currentFrame, cmd);
            }
            coalescedPipelineId = ~0u;
            coalescedCount = 0;
            coalescedName = nullptr;
        };
#endif
        for(auto& step:plan.steps) {
            recordGraphBarriers(cmd,step);
            if(step.rendering) {
#ifdef ZERO_ENABLE_PROFILING
                flushCoalescedZone();
#endif
                computeState = {};
                auto color=makeAttachment(step.color,physical,false), depth=makeAttachment(step.depth,physical,true,frame->depthClear);
                const auto& size=plan.lifetimes[step.color.resource!=Invalid ? step.color.resource : step.depth.resource];
                vk::Rect2D rect{{0,0},{size.width,size.height}};
                vk::RenderingInfo info{}; info.renderArea=rect; info.layerCount=1;
                if(color.imageView) info.setColorAttachments(color);
                if(depth.imageView) info.pDepthAttachment=&depth;
#ifdef ZERO_ENABLE_PROFILING
                if (gpuProfilerEnabled)
                {
                    const char* scopeName = totalScopes <= 1 ? "MainRenderPass"
                        : (scopeIndex == 0 ? "GraphicsPassA" : (scopeIndex == 1 ? "GraphicsPassB" : "GraphicsPassN"));
                    m_gpuProfiler.BeginZone(currentFrame,cmd,scopeName);
                }
#endif
                ++scopeIndex;
                cmd.beginRendering(info);
                cmd.setViewport(0,vk::Viewport(0,0,float(size.width),float(size.height),0,1));
                cmd.setScissor(0,rect);
            }
            for(auto id:step.passes) {
                const auto& c=commands[id]; const auto& n=graph.nodes()[id];
                switch(c.op) {
                case Op::DrawList: recordDrawList(cmd,frame,c.first,c.last); break;
                case Op::NativeUI: case Op::ImGui: recordUI(cmd,frame,c.op); break;
                case Op::FullscreenTriangle: {
                    auto* p=static_cast<VulkanGraphicsPipeline*>(impl.pipelineRegistry.GetBackendResource(c.pipeline));
#ifdef ZERO_ENABLE_PROFILING
                    if (gpuProfilerEnabled)
                    {
                        char zoneLabel[48]{};
                        std::snprintf(zoneLabel, sizeof(zoneLabel), "%s/%s",
                                      n.name.empty() ? "Fullscreen" : n.name.c_str(),
                                      (p->GetDebugName() && p->GetDebugName()[0] != '\0') ? p->GetDebugName() : "Pipeline");
                        m_gpuProfiler.BeginZone(currentFrame, cmd, zoneLabel);
                    }
#endif
                    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics,*p->GetPipeline());
                    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,*p->GetPipelineLayout(),0,*m_bindlessDescriptorSet,nullptr);
                    if(c.constantSize) cmd.pushConstants(*p->GetPipelineLayout(),p->GetPushConstantStages(),0,vk::ArrayProxy<const uint8_t>(c.constantSize,c.constants.data()));
                    cmd.draw(3,1,0,0);
#ifdef ZERO_ENABLE_PROFILING
                    if (gpuProfilerEnabled)
                        m_gpuProfiler.EndZone(currentFrame, cmd);
#endif
                    break;
                }
                case Op::Dispatch: {
                    RHI::ComputeDispatch dispatch{}; dispatch.pipeline=c.pipeline;
                    dispatch.groupCountX=c.groups[0]; dispatch.groupCountY=c.groups[1]; dispatch.groupCountZ=c.groups[2];
                    dispatch.pushConstantSize=c.constantSize; std::memcpy(dispatch.pushConstants,c.constants.data(),c.constantSize);
#ifdef ZERO_ENABLE_PROFILING
                    if (gpuProfilerEnabled && c.pipeline.IsValid())
                    {
                        const uint32_t pid = c.pipeline.GetIndex();
                        const bool expanded = m_gpuProfiler.IsPipelineExpanded(pid);
                        Pipeline* pBase = impl.pipelineRegistry.GetBackendResource(c.pipeline);
                        const char* pName = (pBase && pBase->GetDebugName() && pBase->GetDebugName()[0] != '\0')
                            ? pBase->GetDebugName() : n.name.c_str();
                        if (!expanded)
                        {
                            if (coalescedPipelineId != pid)
                            {
                                flushCoalescedZone();
                                coalescedPipelineId = pid;
                                coalescedCount = 1;
                                coalescedName = pName;
                                m_gpuProfiler.BeginZone(currentFrame, cmd, pName, pid, 1, false);
                            }
                            else
                            {
                                ++coalescedCount;
                            }
                            executeComputeDispatches(cmd, {&dispatch, 1}, n.name.c_str(), &computeState, false);
                        }
                        else
                        {
                            flushCoalescedZone();
                            char zoneLabel[48]{};
                            std::snprintf(zoneLabel, sizeof(zoneLabel), "%s/%s", n.name.c_str(), pName);
                            m_gpuProfiler.BeginZone(currentFrame, cmd, zoneLabel, pid, 1, true);
                            executeComputeDispatches(cmd, {&dispatch, 1}, n.name.c_str(), &computeState, false);
                            m_gpuProfiler.EndZone(currentFrame, cmd);
                        }
                    }
                    else
#endif
                    {
                        executeComputeDispatches(cmd,{&dispatch,1},n.name.c_str(),&computeState);
                    }
                    break;
                }
                case Op::FillBuffer:
#ifdef ZERO_ENABLE_PROFILING
                    flushCoalescedZone();
#endif
                    cmd.fillBuffer(physical[n.uses[0].value.resource].buffer->GetHandle(),0,VK_WHOLE_SIZE,c.fillValue); break;
                case Op::Copy: {
#ifdef ZERO_ENABLE_PROFILING
                    flushCoalescedZone();
#endif
                    auto* src=physical[n.uses[0].value.resource].buffer; auto* dst=physical[n.uses[1].value.resource].buffer;
                    cmd.copyBuffer(src->GetHandle(),dst->GetHandle(),vk::BufferCopy(0,0,src->GetSize())); break;
                }
                case Op::LegacyPre: {
#ifdef ZERO_ENABLE_PROFILING
                    flushCoalescedZone();
#endif
                    if(frame->gpuDriven.enabled && frame->gpuDriven.countBuffer.IsValid()) {
                        auto* b=static_cast<VulkanBuffer*>(impl.bufferRegistry.GetBackendResource(frame->gpuDriven.countBuffer));
                        if(b) {
                            cmd.fillBuffer(b->GetHandle(),0,sizeof(uint32_t),0);
                            vk::MemoryBarrier2 fill{PS::eTransfer,VA::eTransferWrite,PS::eComputeShader,VA::eShaderStorageRead|VA::eShaderStorageWrite};
                            cmd.pipelineBarrier2(vk::DependencyInfo{}.setMemoryBarriers(fill));
                        }
                    }
                    executeComputeDispatches(cmd,frame->preComputeDispatches,"Pre",&computeState); break;
                }
                case Op::LegacyPost:
#ifdef ZERO_ENABLE_PROFILING
                    flushCoalescedZone();
#endif
                    executeComputeDispatches(cmd,frame->postComputeDispatches,"Post",&computeState); break;
                case Op::Capture: {
                    vk::BufferImageCopy copy{};
                    copy.imageSubresource={vk::ImageAspectFlagBits::eColor,0,0,1};
                    copy.imageExtent=vk::Extent3D(extent.width,extent.height,1);
                    cmd.copyImageToBuffer(m_swapchain.GetImages()[imageIndex],vk::ImageLayout::eTransferSrcOptimal,m_captureBuffer.buffer,copy);
                    vk::MemoryBarrier2 host{PS::eTransfer,VA::eTransferWrite,PS::eHost,VA::eHostRead};
                    cmd.pipelineBarrier2(vk::DependencyInfo{}.setMemoryBarriers(host));
                    m_captureBuffer.format=m_swapchain.GetFormat(); m_recordedCapture=true; break;
                }
                case Op::Present: case Op::Export: break;
                }
            }
            if(step.rendering) {
                cmd.endRendering();
#ifdef ZERO_ENABLE_PROFILING
                if (gpuProfilerEnabled)
                    m_gpuProfiler.EndZone(currentFrame,cmd);
#endif
            }
        }
#ifdef ZERO_ENABLE_PROFILING
        flushCoalescedZone();
        if (gpuProfilerEnabled)
            m_gpuProfiler.EndZone(currentFrame,cmd);
#endif
#ifdef ZERO_ENABLE_TRACY
        if (gpuProfilerEnabled && m_tracyVkCtx)
            TracyVkCollect(m_tracyVkCtx,*cmd);
#endif
        cmd.end();
        for(uint32_t r=0;r<physical.size();++r) {
            auto& d=graph.resources()[r].desc;
            if(d.source==Source::SceneDepth) m_nextDepthState=plan.finalStates[r];
            if(d.kind==Kind::Buffer && d.source==Source::External && plan.lifetimes[r].first!=Invalid)
                getOrAddFlatState(m_nextBufferStates, physical[r].buffer->GetHandle())=plan.finalStates[r];
            if(d.kind==Kind::Image && d.source==Source::External && plan.lifetimes[r].first!=Invalid) {
                getOrAddFlatState(m_nextTextureStates, d.handle)=plan.finalStates[r];
                if(physical[r].texture)
                    m_nextTextureLayouts.emplace_back(physical[r].texture, imageLayout(plan.finalStates[r].layout));
            }
        }
    }
}
