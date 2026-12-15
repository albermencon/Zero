#include "pch.h"
#include "VulkanPhysicalDevice.h"
#include <Engine/Log.h>
#if defined(__INTELLISENSE__) || !defined(USE_CPP20_MODULES)
#include <vulkan/vulkan_raii.hpp>
#else
import vulkan_hpp;
#endif

namespace Zero 
{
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
            const uint32_t storageSlots = storage && resources > 8196 ? std::min({96u, resources-8196,
                limits.maxDescriptorSetUpdateAfterBindStorageImages, limits.maxPerStageDescriptorUpdateAfterBindStorageImages}) : 0;
            // Both sampled-image arrays share the set and per-stage budgets.
            const uint32_t capacity = std::min({16384u, (resources - 4 - storageSlots) / 2,
                limits.maxDescriptorSetUpdateAfterBindSampledImages / 2,
                limits.maxPerStageDescriptorUpdateAfterBindSampledImages / 2});
            if (capacity >= 4096 && score > bestScore)
            {
                bestScore = score;
                m_physicalDevice = device;
                m_maxBindlessSampledImages = capacity;
                m_storageCapacity = storageSlots;
            }
        }

        if (!bestScore) {
            ZERO_CORE_ERROR("failed to find a suitable GPU");
            throw std::runtime_error("failed to find a suitable GPU!");
        }

        auto props = m_physicalDevice.getProperties();
        auto memProps = m_physicalDevice.getMemoryProperties();
        auto limits = props.limits;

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
	}
}
