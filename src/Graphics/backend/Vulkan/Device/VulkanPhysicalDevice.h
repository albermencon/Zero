#pragma once
#include <cstdint>
#include <string_view>
#include <vector>
#if defined(__INTELLISENSE__) || !defined(USE_CPP20_MODULES)
#include <vulkan/vulkan_raii.hpp>
#else
import vulkan_hpp;
#endif

namespace Zero 
{
	struct DeviceExtensionSpec
	{
		const char* name = nullptr;
		bool required = false;
	};

	struct DeviceCapabilities
	{
		std::vector<const char*> enabledExtensions;
		bool meshShaderSupported = false;
		bool taskShaderSupported = false;
		uint32_t maxMeshWorkGroupCount[3]{};
		uint32_t maxMeshOutputVertices = 0;
		uint32_t maxMeshOutputPrimitives = 0;
		uint32_t maxTaskWorkGroupCount[3]{};

		[[nodiscard]] bool hasExtension(std::string_view name) const noexcept;
	};

	class VulkanPhysicalDevice
	{
	public:
		VulkanPhysicalDevice(const vk::raii::Instance& instance);
		~VulkanPhysicalDevice() = default;

		uint32_t GetStorageCapacity() const { return m_storageCapacity; }
		uint32_t GetMaxBindlessSampledImages() const { return m_maxBindlessSampledImages; }
		const vk::raii::PhysicalDevice& Get() const { return m_physicalDevice; }
		const DeviceCapabilities& GetCapabilities() const noexcept { return m_capabilities; }
		bool HasExtension(std::string_view name) const noexcept { return m_capabilities.hasExtension(name); }
		bool SupportsMeshShaders() const noexcept { return m_capabilities.meshShaderSupported; }
		bool SupportsTaskShaders() const noexcept { return m_capabilities.taskShaderSupported; }

	private:
		void pickPhysicalDevice(const vk::raii::Instance& instance);

	private:
		uint32_t m_storageCapacity = 0;
		uint32_t m_maxBindlessSampledImages = 0;
		DeviceCapabilities m_capabilities{};
		vk::raii::PhysicalDevice m_physicalDevice = nullptr;
	};
}
