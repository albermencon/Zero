#include "pch.h"
#include "Graphics/backend/Vulkan/Pipeline/VulkanComputePipeline.h"
#include "Graphics/backend/Vulkan/Shader/ShaderModule.h"
#include "Graphics/backend/Vulkan/Device/VulkanLogicalDevice.h"
#include "Graphics/backend/Vulkan/Translator/VulkanTranslator.h"

#include <vector>
#include <stdexcept>

namespace Zero
{
    VulkanComputePipeline::VulkanComputePipeline(VulkanLogicalDevice* device, const ComputePipelineDesc& desc, vk::DescriptorSetLayout globalLayout, const vk::raii::PipelineCache* pipelineCache)
        : m_device(device)
    {
#if defined(ZERO_DEBUG) || defined(ZERO_ENABLE_PROFILING)
        SetDebugName(desc.debugName, "ComputePipeline");
#endif
        createComputePipeline(desc, globalLayout, pipelineCache);
    }

    void VulkanComputePipeline::createComputePipeline(const ComputePipelineDesc& desc, vk::DescriptorSetLayout globalLayout, const vk::raii::PipelineCache* pipelineCache)
    {
        const auto& shader = desc.computeShader;
        const bool embedded = shader.spvData && shader.spvSize > 0;
        if (!embedded && !shader.path)
        {
            throw std::runtime_error("Compute pipeline requires SPIR-V data or a valid compute shader path.");
        }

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
        for (const auto& pc : desc.pushConstants)
        {
            m_pushConstantSize += pc.size;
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

        auto computeSource = embedded
            ? SpirVSource::fromEmbedded({ static_cast<const char*>(shader.spvData), shader.spvSize })
            : SpirVSource::fromFile(shader.path);
        auto computeModule = ShaderModule(m_device->Get(), std::move(computeSource));
        const char* ep = desc.computeShader.entryPoint ? desc.computeShader.entryPoint : "main";

        vk::PipelineShaderStageCreateInfo stageInfo{};
        stageInfo.stage = vk::ShaderStageFlagBits::eCompute;
        stageInfo.module = computeModule.handle();
        stageInfo.pName = ep;

        vk::ComputePipelineCreateInfo computeInfo{};
        computeInfo.stage = stageInfo;
        computeInfo.layout = *m_pipelineLayout;

        ZERO_CORE_INFO("Created compute pipeline {0} with path {1} and {2} push constants",
            desc.debugName ? desc.debugName : "<unnamed>",
            shader.path ? shader.path : "<embedded>",
            m_pushConstantSize);

        m_pipeline = (pipelineCache && **pipelineCache)
            ? vk::raii::Pipeline(m_device->Get(), *pipelineCache, computeInfo)
            : vk::raii::Pipeline(m_device->Get(), nullptr, computeInfo);
    }
}

