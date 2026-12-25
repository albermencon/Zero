#pragma once
#include <string_view>
#include "Graphics/backend/Vulkan/Device/VulkanPhysicalDevice.h"
#if defined(__INTELLISENSE__) || !defined(USE_CPP20_MODULES)
#include <vulkan/vulkan_raii.hpp>
#else
import vulkan_hpp;
#endif

namespace Zero 
{
	class VulkanLogicalDevice
	{
	public:
		VulkanLogicalDevice(const vk::raii::SurfaceKHR& surface, const vk::raii::PhysicalDevice& physicalDevice, const DeviceCapabilities& capabilities);
		~VulkanLogicalDevice() = default;

		// Getter
		const vk::raii::Device& Get() const { return m_device; }
		const vk::raii::Queue& GetGraphicsQueue() const { return m_graphicsQueue; }
		const vk::raii::Queue& GetPresentQueue() const { return m_presentQueue; }
		const uint32_t& GetFamilyGraphicsIndex() const { return graphicsFamilyIndex; }
		const uint32_t& GetFamilyPresentIndex() const { return presentFamilyIndex; }
		bool HasExtension(std::string_view name) const noexcept { return m_capabilities.hasExtension(name); }
		bool SupportsMeshShaders() const noexcept { return m_capabilities.meshShaderSupported; }
		bool SupportsTaskShaders() const noexcept { return m_capabilities.taskShaderSupported; }

	private:
		void createLogicalDevice(const vk::raii::SurfaceKHR& surface, const vk::raii::PhysicalDevice& physicalDevice);
		uint32_t findQueueFamilies(const vk::raii::PhysicalDevice& physicalDevice);

	private:
		DeviceCapabilities m_capabilities{};
		vk::raii::Device m_device = nullptr;
		vk::raii::Queue m_graphicsQueue = nullptr;
		vk::raii::Queue m_presentQueue = nullptr;
		uint32_t graphicsFamilyIndex = UINT32_MAX;
		uint32_t presentFamilyIndex = UINT32_MAX;
	};
}
