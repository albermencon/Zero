#include "pch.h"
#include "Graphics/backend/Vulkan/Pipeline/VulkanGraphicsPipeline.h"
#include "Graphics/backend/Vulkan/Shader/ShaderModule.h"
#include "Graphics/backend/Vulkan/Shader/ShaderProgram.h"
#include "Graphics/backend/Vulkan/Device/VulkanLogicalDevice.h"
#include "Graphics/backend/Vulkan/Translator/VulkanTranslator.h"

#include <iostream>
#include <stdexcept>
#include <vector>
#include <cstring>

namespace Zero
{
    VulkanGraphicsPipeline::VulkanGraphicsPipeline(VulkanLogicalDevice* device, const GraphicsPipelineDesc& desc, vk::DescriptorSetLayout globalLayout, const vk::raii::PipelineCache* pipelineCache)
        : m_device(device)
    {
#if defined(ZERO_DEBUG) || defined(ZERO_ENABLE_PROFILING)
        SetDebugName(desc.debugName, "GraphicsPipeline");
#endif
        if (desc.blendState.attachmentCount != desc.renderTargetLayout.colorCount)
            throw std::invalid_argument("Blend attachment count differs from target layout");
        if (desc.renderTargetLayout.colorCount == 1) m_color = Vulkan::toVkFormat(desc.renderTargetLayout.colorFormats[0]);
        m_depth = Vulkan::toVkFormat(desc.renderTargetLayout.depthStencilFormat);
        m_writesDepth = desc.depthStencilState.depthWriteEnable && desc.depthStencilState.depthTestEnable;
        m_singleSample = desc.multisampleState.sampleCount == SampleCount::Count1;
        createFromDesc(desc, globalLayout, pipelineCache);
    }

    void VulkanGraphicsPipeline::createFromDesc(const GraphicsPipelineDesc& desc, vk::DescriptorSetLayout globalLayout, const vk::raii::PipelineCache* pipelineCache)
    {
        ShaderProgram shaderProgram;
        std::vector<ShaderModule> ownedModules;
        ownedModules.reserve(8);

        const bool usesMesh = desc.shaders.hasMesh();
        const bool usesTask = desc.shaders.hasTask();
        if ((usesMesh || usesTask) && !m_device->SupportsMeshShaders())
        {
            throw std::runtime_error("Mesh/task shader pipeline requested, but VK_EXT_mesh_shader is not supported by the device.");
        }
        if (usesTask && !m_device->SupportsTaskShaders())
        {
            throw std::runtime_error("Task shader pipeline requested, but taskShader feature is not supported by the device.");
        }
        if (usesTask && !usesMesh)
        {
            throw std::runtime_error("Task shader pipeline requires a mesh shader stage.");
        }
        if (usesMesh && desc.shaders.hasVertex())
        {
            throw std::runtime_error("Mesh shader pipeline cannot also specify a vertex shader stage.");
        }

        auto loadStage = [&](const ShaderDesc& sd, auto stageFactory) {
            auto source = (sd.spvData && sd.spvSize > 0)
                ? SpirVSource::fromEmbedded({ static_cast<const char*>(sd.spvData), sd.spvSize })
                : SpirVSource::fromFile(sd.path);
            ownedModules.emplace_back(m_device->Get(), std::move(source));
            const char* ep = sd.entryPoint ? sd.entryPoint : "main";
            shaderProgram.addStage(stageFactory(ownedModules.back(), ep));
        };

        if (usesTask)
            loadStage(desc.shaders.task, ShaderStage::task);
        if (usesMesh)
            loadStage(desc.shaders.mesh, ShaderStage::mesh);
        else if (desc.shaders.hasVertex())
            loadStage(desc.shaders.vertex, ShaderStage::vertex);

        if (desc.shaders.hasFragment())
            loadStage(desc.shaders.fragment, ShaderStage::fragment);

        if (shaderProgram.stageCount() == 0)
        {
            throw std::runtime_error("Graphics pipeline requires at least one shader stage.");
        }

        std::vector<vk::DynamicState> dynamicStates = {
            vk::DynamicState::eViewport,
            vk::DynamicState::eScissor
        };

        vk::PipelineDynamicStateCreateInfo dynamicState{};
        dynamicState.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
        dynamicState.pDynamicStates = dynamicStates.data();

        std::vector<vk::DescriptorSetLayoutBinding> bindings;
        bindings.reserve(desc.bindings.size());
        for (const auto& b : desc.bindings)
        {
            bindings.push_back(vk::DescriptorSetLayoutBinding{
                b.binding,
                Vulkan::toVkDescriptorType(b.type),
                b.count,
                Vulkan::toVkShaderStageFlags(b.stages)
            });
        }

        vk::DescriptorSetLayoutCreateInfo descLayoutInfo{};
        descLayoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
        descLayoutInfo.pBindings = bindings.data();

        vk::DescriptorSetLayout layouts[2]{};
        uint32_t layoutCount = 0;
        if (globalLayout)
            layouts[layoutCount++] = globalLayout;
        if (!bindings.empty())
        {
            m_descriptorSetLayout = vk::raii::DescriptorSetLayout(m_device->Get(), descLayoutInfo);
            layouts[layoutCount++] = *m_descriptorSetLayout;
        }

        std::vector<vk::PushConstantRange> pushConstants;
        pushConstants.reserve(desc.pushConstants.size());
        m_pushConstantSize = 0;
        m_pushConstantStages = {};
        for (const auto& pc : desc.pushConstants)
        {
            m_pushConstantSize = std::max(m_pushConstantSize, pc.offset + pc.size);
            m_pushConstantStages |= Vulkan::toVkShaderStageFlags(pc.stages);
            pushConstants.push_back(vk::PushConstantRange{
                Vulkan::toVkShaderStageFlags(pc.stages),
                pc.offset,
                pc.size
            });
        }

        vk::PipelineLayoutCreateInfo pipelineLayoutInfo{};
        pipelineLayoutInfo.setLayoutCount = layoutCount;
        pipelineLayoutInfo.pSetLayouts = layouts;
        if (!pushConstants.empty())
        {
            pipelineLayoutInfo.pushConstantRangeCount = static_cast<uint32_t>(pushConstants.size());
            pipelineLayoutInfo.pPushConstantRanges = pushConstants.data();
        }

        m_pipelineLayout = vk::raii::PipelineLayout(m_device->Get(), pipelineLayoutInfo);

        std::vector<vk::Format> colorFormats;
        colorFormats.reserve(desc.renderTargetLayout.colorCount);
        for (uint32_t i = 0; i < desc.renderTargetLayout.colorCount; ++i)
        {
            colorFormats.push_back(Vulkan::toVkFormat(desc.renderTargetLayout.colorFormats[i]));
        }

        vk::PipelineRenderingCreateInfo pipelineRenderingCreateInfo{};
        pipelineRenderingCreateInfo.colorAttachmentCount = static_cast<uint32_t>(colorFormats.size());
        pipelineRenderingCreateInfo.pColorAttachmentFormats = colorFormats.empty() ? nullptr : colorFormats.data();
        if (desc.renderTargetLayout.depthStencilFormat != PixelFormat::Undefined)
        {
            pipelineRenderingCreateInfo.depthAttachmentFormat = Vulkan::toVkFormat(desc.renderTargetLayout.depthStencilFormat);
        }

        std::vector<vk::VertexInputBindingDescription> bindingDescriptions;
        bindingDescriptions.reserve(desc.vertexLayout.numBindings());
        for (uint32_t i = 0; i < desc.vertexLayout.numBindings(); ++i)
        {
            const auto& b = desc.vertexLayout.bindingData()[i];
            bindingDescriptions.push_back(vk::VertexInputBindingDescription{
                b.binding,
                b.stride,
                Vulkan::toVkInputRate(b.inputRate)
            });
        }

        std::vector<vk::VertexInputAttributeDescription> attributeDescriptions;
        attributeDescriptions.reserve(desc.vertexLayout.numAttributes());
        for (uint32_t i = 0; i < desc.vertexLayout.numAttributes(); ++i)
        {
            const auto& a = desc.vertexLayout.attributeData()[i];
            attributeDescriptions.push_back(vk::VertexInputAttributeDescription{
                a.location,
                a.binding,
                Vulkan::toVkFormat(a.format),
                a.offset
            });
        }

        vk::PipelineVertexInputStateCreateInfo vertexInputInfo{};
        vertexInputInfo.vertexBindingDescriptionCount = static_cast<uint32_t>(bindingDescriptions.size());
        vertexInputInfo.pVertexBindingDescriptions = bindingDescriptions.data();
        vertexInputInfo.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributeDescriptions.size());
        vertexInputInfo.pVertexAttributeDescriptions = attributeDescriptions.data();

        vk::PipelineInputAssemblyStateCreateInfo inputAssembly{};
        inputAssembly.topology = Vulkan::toVkTopology(desc.topology);
        inputAssembly.primitiveRestartEnable = desc.primitiveRestart ? VK_TRUE : VK_FALSE;

        vk::PipelineViewportStateCreateInfo viewportState{};
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;

        vk::PipelineRasterizationStateCreateInfo rasterizer{};
        rasterizer.depthClampEnable = desc.rasterizerState.depthClampEnable ? vk::True : vk::False;
        rasterizer.rasterizerDiscardEnable = vk::False;
        rasterizer.polygonMode = Vulkan::toVkPolygonMode(desc.rasterizerState.fillMode);
        rasterizer.cullMode = Vulkan::toVkCullMode(desc.rasterizerState.cullMode);
        rasterizer.frontFace = Vulkan::toVkFrontFace(desc.rasterizerState.frontFace);
        rasterizer.depthBiasEnable = desc.rasterizerState.depthBiasEnable ? vk::True : vk::False;
        rasterizer.depthBiasConstantFactor = desc.rasterizerState.depthBiasConstant;
        rasterizer.depthBiasClamp = desc.rasterizerState.depthBiasClamp;
        rasterizer.depthBiasSlopeFactor = desc.rasterizerState.depthBiasSlopeFactor;
        rasterizer.lineWidth = desc.rasterizerState.lineWidth;

        vk::PipelineMultisampleStateCreateInfo multisampling{};
        multisampling.rasterizationSamples = Vulkan::toVkSampleCount(desc.multisampleState.sampleCount);
        multisampling.sampleShadingEnable = desc.multisampleState.sampleShadingEnable ? vk::True : vk::False;
        multisampling.minSampleShading = desc.multisampleState.minSampleShading;

        vk::PipelineDepthStencilStateCreateInfo depthStencil{};
        depthStencil.depthTestEnable = desc.depthStencilState.depthTestEnable ? vk::True : vk::False;
        depthStencil.depthWriteEnable = desc.depthStencilState.depthWriteEnable ? vk::True : vk::False;
        depthStencil.depthCompareOp = Vulkan::toVkCompareOp(desc.depthStencilState.depthCompareOp);
        depthStencil.depthBoundsTestEnable = desc.depthStencilState.depthBoundsTestEnable ? vk::True : vk::False;
        depthStencil.minDepthBounds = desc.depthStencilState.minDepthBounds;
        depthStencil.maxDepthBounds = desc.depthStencilState.maxDepthBounds;
        depthStencil.stencilTestEnable = desc.depthStencilState.stencilTestEnable ? vk::True : vk::False;
        depthStencil.front = Vulkan::toVkStencilOpState(
            desc.depthStencilState.front,
            desc.depthStencilState.stencilReadMask,
            desc.depthStencilState.stencilWriteMask,
            desc.depthStencilState.stencilRef);
        depthStencil.back = Vulkan::toVkStencilOpState(
            desc.depthStencilState.back,
            desc.depthStencilState.stencilReadMask,
            desc.depthStencilState.stencilWriteMask,
            desc.depthStencilState.stencilRef);

        std::vector<vk::PipelineColorBlendAttachmentState> colorBlendAttachments;
        colorBlendAttachments.reserve(desc.blendState.attachmentCount);
        for (uint32_t i = 0; i < desc.blendState.attachmentCount; ++i)
        {
            const auto& att = desc.blendState.attachments[i];
            vk::PipelineColorBlendAttachmentState b{};
            b.blendEnable = att.blendEnable ? vk::True : vk::False;
            b.srcColorBlendFactor = Vulkan::toVkBlendFactor(att.srcColorFactor);
            b.dstColorBlendFactor = Vulkan::toVkBlendFactor(att.dstColorFactor);
            b.colorBlendOp = Vulkan::toVkBlendOp(att.colorBlendOp);
            b.srcAlphaBlendFactor = Vulkan::toVkBlendFactor(att.srcAlphaFactor);
            b.dstAlphaBlendFactor = Vulkan::toVkBlendFactor(att.dstAlphaFactor);
            b.alphaBlendOp = Vulkan::toVkBlendOp(att.alphaBlendOp);
            b.colorWriteMask = Vulkan::toVkColorWriteMask(att.writeMask);
            colorBlendAttachments.push_back(b);
        }

        vk::PipelineColorBlendStateCreateInfo colorBlending{};
        colorBlending.logicOpEnable = desc.blendState.logicOpEnable ? vk::True : vk::False;
        colorBlending.logicOp = Vulkan::toVkLogicOp(desc.blendState.logicOp);
        colorBlending.attachmentCount = static_cast<uint32_t>(colorBlendAttachments.size());
        colorBlending.pAttachments = colorBlendAttachments.empty() ? nullptr : colorBlendAttachments.data();
        std::memcpy(colorBlending.blendConstants.data(), desc.blendState.blendConstants, sizeof(float) * 4);

        vk::GraphicsPipelineCreateInfo pipelineInfo{};
        pipelineInfo.pNext = &pipelineRenderingCreateInfo;
        pipelineInfo.stageCount = shaderProgram.stageCount();
        pipelineInfo.pStages = shaderProgram.stageInfos().data();
        pipelineInfo.pVertexInputState = usesMesh ? nullptr : &vertexInputInfo;
        pipelineInfo.pInputAssemblyState = usesMesh ? nullptr : &inputAssembly;
        pipelineInfo.pViewportState = &viewportState;
        pipelineInfo.pRasterizationState = &rasterizer;
        pipelineInfo.pMultisampleState = &multisampling;
        pipelineInfo.pDepthStencilState = &depthStencil;
        pipelineInfo.pColorBlendState = &colorBlending;
        pipelineInfo.pDynamicState = &dynamicState;
        pipelineInfo.layout = *m_pipelineLayout;
        pipelineInfo.renderPass = nullptr;

        m_pipeline = (pipelineCache && **pipelineCache)
            ? vk::raii::Pipeline(m_device->Get(), *pipelineCache, pipelineInfo)
            : vk::raii::Pipeline(m_device->Get(), nullptr, pipelineInfo);
    }
}

