#pragma once
#if defined(__INTELLISENSE__) || !defined(USE_CPP20_MODULES)
#include <vulkan/vulkan_raii.hpp>
#else
import vulkan_hpp;
#endif

namespace Zero 
{
	class VulkanPhysicalDevice
	{
	public:
		VulkanPhysicalDevice(const vk::raii::Instance& instance);
		~VulkanPhysicalDevice() = default;

		uint32_t GetStorageCapacity() const { return m_storageCapacity; }
        uint32_t GetMaxBindlessSampledImages() const { return m_maxBindlessSampledImages; }
		const vk::raii::PhysicalDevice& Get() const { return m_physicalDevice; }

	private:
		void pickPhysicalDevice(const vk::raii::Instance& instance);

	private:
		uint32_t m_storageCapacity = 0;
        uint32_t m_maxBindlessSampledImages = 0;
		vk::raii::PhysicalDevice m_physicalDevice = nullptr;
	};
}
