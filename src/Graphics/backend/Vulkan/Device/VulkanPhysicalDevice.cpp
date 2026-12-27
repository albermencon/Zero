#include "pch.h"
#include "VulkanPhysicalDevice.h"
#include <Engine/Log.h>
#include <algorithm>
#include <string_view>
#if defined(__INTELLISENSE__) || !defined(USE_CPP20_MODULES)
#include <vulkan/vulkan_raii.hpp>
#else
import vulkan_hpp;
#endif

namespace Zero 
{
	namespace
	{
		constexpr DeviceExtensionSpec kDeviceExtensions[] = {
			{ VK_KHR_SWAPCHAIN_EXTENSION_NAME, true },
			{ VK_EXT_MESH_SHADER_EXTENSION_NAME, false },
		};

		[[nodiscard]] bool hasAvailableExtension(
			const std::vector<vk::ExtensionProperties>& available,
			std::string_view name) noexcept
		{
			return std::ranges::any_of(available, [name](const vk::ExtensionProperties& ext) {
				return std::string_view(ext.extensionName.data()) == name;
			});
		}
	}

	bool DeviceCapabilities::hasExtension(std::string_view name) const noexcept
	{
		return std::ranges::any_of(enabledExtensions, [name](const char* ext) {
			return ext && std::string_view(ext) == name;
		});
	}

	VulkanPhysicalDevice::VulkanPhysicalDevice(const vk::raii::Instance& instance)
	{
		pickPhysicalDevice(instance);
	}
	void VulkanPhysicalDevice::pickPhysicalDevice(const vk::raii::Instance& instance)
	{
        std::vector<vk::raii::PhysicalDevice> devices = instance.enumeratePhysicalDevices();
        uint32_t bestScore = 0;
        for (const auto& device : devices) {
            auto deviceProperties = device.getProperties();

            uint32_t score = 0;

            if (deviceProperties.apiVersion < VK_API_VERSION_1_3)
            {
                continue;
            }

            const auto availableExtensions = device.enumerateDeviceExtensionProperties();
            DeviceCapabilities candidateCaps{};
            candidateCaps.enabledExtensions.reserve(std::size(kDeviceExtensions));
            bool missingRequired = false;
            for (const auto& spec : kDeviceExtensions)
            {
                if (hasAvailableExtension(availableExtensions, spec.name))
                {
                    candidateCaps.enabledExtensions.push_back(spec.name);
                }
                else if (spec.required)
                {
                    missingRequired = true;
                    break;
                }
            }
            if (missingRequired)
            {
                continue;
            }

            // Discrete GPUs have a significant performance advantage
            if (deviceProperties.deviceType == vk::PhysicalDeviceType::eDiscreteGpu) {
                score += 1000;
            }

            // Maximum possible size of textures affects graphics quality
            score += deviceProperties.limits.maxImageDimension2D;

            const auto features = device.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan12Features>();
            const auto& core = features.get<vk::PhysicalDeviceFeatures2>().features;
            const auto& f = features.get<vk::PhysicalDeviceVulkan12Features>();
            if (!core.geometryShader || !core.shaderSampledImageArrayDynamicIndexing ||
                !f.descriptorBindingPartiallyBound || !f.descriptorBindingSampledImageUpdateAfterBind ||
                !f.runtimeDescriptorArray || !f.shaderSampledImageArrayNonUniformIndexing)
                continue;

            const auto properties = device.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceVulkan12Properties>();
            const auto& limits = properties.get<vk::PhysicalDeviceVulkan12Properties>();
            const uint32_t resources = std::min(limits.maxPerStageUpdateAfterBindResources,
                                                limits.maxUpdateAfterBindDescriptorsInAllPools);
            if (resources < 4 || limits.maxDescriptorSetUpdateAfterBindSamplers < 4 ||
                limits.maxPerStageDescriptorUpdateAfterBindSamplers < 4)
                continue;

            const bool storage = core.shaderStorageImageArrayDynamicIndexing && f.descriptorBindingStorageImageUpdateAfterBind;
            const uint32_t storageSlots = storage && resources > 8196 ? std::min({256u, resources-8196,
                limits.maxDescriptorSetUpdateAfterBindStorageImages, limits.maxPerStageDescriptorUpdateAfterBindStorageImages}) : 0;
            // All sampled-image arrays (2D, 2DArray, Cube, 3D) share the set and per-stage budgets.
            const uint32_t capacity = std::min({16384u, (resources - 4 - storageSlots) / 4,
                limits.maxDescriptorSetUpdateAfterBindSampledImages / 4,
                limits.maxPerStageDescriptorUpdateAfterBindSampledImages / 4});
            if (capacity >= 4096 && score > bestScore)
            {
                bestScore = score;
                m_physicalDevice = device;
                m_maxBindlessSampledImages = capacity;
                m_storageCapacity = storageSlots;
                m_capabilities = std::move(candidateCaps);
            }
        }

        if (!bestScore) {
            ZERO_CORE_ERROR("failed to find a suitable GPU");
            throw std::runtime_error("failed to find a suitable GPU!");
        }

        if (m_capabilities.hasExtension(VK_EXT_MESH_SHADER_EXTENSION_NAME))
        {
            const auto meshFeaturesChain = m_physicalDevice.getFeatures2<
                vk::PhysicalDeviceFeatures2,
                vk::PhysicalDeviceMeshShaderFeaturesEXT>();
            const auto& meshFeatures = meshFeaturesChain.get<vk::PhysicalDeviceMeshShaderFeaturesEXT>();
            m_capabilities.meshShaderSupported = (meshFeatures.meshShader == VK_TRUE);
            m_capabilities.taskShaderSupported = (meshFeatures.taskShader == VK_TRUE);

            const auto meshPropsChain = m_physicalDevice.getProperties2<
                vk::PhysicalDeviceProperties2,
                vk::PhysicalDeviceMeshShaderPropertiesEXT>();
            const auto& meshProps = meshPropsChain.get<vk::PhysicalDeviceMeshShaderPropertiesEXT>();
            for (uint32_t i = 0; i < 3; ++i)
            {
                m_capabilities.maxMeshWorkGroupCount[i] = meshProps.maxMeshWorkGroupCount[i];
                m_capabilities.maxTaskWorkGroupCount[i] = meshProps.maxTaskWorkGroupCount[i];
            }
            m_capabilities.maxMeshOutputVertices = meshProps.maxMeshOutputVertices;
            m_capabilities.maxMeshOutputPrimitives = meshProps.maxMeshOutputPrimitives;
        }

        auto props = m_physicalDevice.getProperties();
        auto memProps = m_physicalDevice.getMemoryProperties();

        uint64_t deviceLocalBytes = 0;
        for (uint32_t i = 0; i < memProps.memoryHeapCount; i++)
        {
            if (memProps.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal)
            {
                deviceLocalBytes += memProps.memoryHeaps[i].size;
            }
        }

        double vramGB = deviceLocalBytes / (1024.0 * 1024.0 * 1024.0);

        const char* vendorName = "Unknown";

        switch (props.vendorID)
        {
        case 0x1002: vendorName = "AMD"; break;
        case 0x10DE: vendorName = "NVIDIA"; break;
        case 0x8086: vendorName = "Intel"; break;
        case 0x13B5: vendorName = "ARM"; break;
        case 0x5143: vendorName = "Qualcomm"; break;
        }

        uint32_t apiVersion = props.apiVersion;
        uint32_t driverVersion = props.driverVersion;
        const char* deviceName = props.deviceName;
        ZERO_CORE_INFO("GPU Name: {}", deviceName);
        ZERO_CORE_INFO("Vulkan API Version: {}.{}.{}",
            VK_VERSION_MAJOR(apiVersion),
            VK_VERSION_MINOR(apiVersion),
            VK_VERSION_PATCH(apiVersion));
        ZERO_CORE_INFO("Driver Version: {}.{}.{}",
            VK_VERSION_MAJOR(driverVersion),
            VK_VERSION_MINOR(driverVersion),
            VK_VERSION_PATCH(driverVersion));
        ZERO_CORE_INFO("VRAM: {:.0f} GB", vramGB);
        ZERO_CORE_INFO("Vendor: {0}", vendorName);
        if (m_capabilities.meshShaderSupported)
        {
            ZERO_CORE_INFO("VK_EXT_mesh_shader: supported (taskShader={}, maxMeshWorkGroupCount=[{},{},{}], maxMeshOutputVertices={}, maxMeshOutputPrimitives={})",
                m_capabilities.taskShaderSupported,
                m_capabilities.maxMeshWorkGroupCount[0],
                m_capabilities.maxMeshWorkGroupCount[1],
                m_capabilities.maxMeshWorkGroupCount[2],
                m_capabilities.maxMeshOutputVertices,
                m_capabilities.maxMeshOutputPrimitives);
        }
        else if (m_capabilities.hasExtension(VK_EXT_MESH_SHADER_EXTENSION_NAME))
        {
            ZERO_CORE_WARN("VK_EXT_mesh_shader: advertised, but meshShader feature is unsupported");
        }
        else
        {
            ZERO_CORE_INFO("VK_EXT_mesh_shader: not supported");
        }
	}
}
