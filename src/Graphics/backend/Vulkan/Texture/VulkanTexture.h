#pragma once
#include "Graphics/core/Texture.h"
#include <vk_mem_alloc.h>

#if defined(__INTELLISENSE__) || !defined(USE_CPP20_MODULES)
#include <vulkan/vulkan_raii.hpp>
#else
import vulkan_hpp;
#endif

namespace Zero
{
    class VulkanMemory;

    class VulkanTexture final : public Texture
    {
    public:
        VulkanTexture(VulkanMemory* allocator,
                      VkImage image,
                      VmaAllocation allocation,
                      vk::raii::ImageView imageView,
                      vk::Format vkFormat,
                      const ImageDesc& desc,
                      uint64_t version);
        ~VulkanTexture() override;

        [[nodiscard]] VkImage GetHandle() const noexcept { return m_image; }
        [[nodiscard]] vk::ImageView GetImageView() const noexcept { return *m_imageView; }
        [[nodiscard]] vk::Format GetVkFormat() const noexcept { return m_vkFormat; }
        [[nodiscard]] vk::ImageLayout GetLayout() const noexcept { return m_currentLayout; }
        void SetLayout(vk::ImageLayout layout) noexcept { m_currentLayout = layout; }
        [[nodiscard]] bool IsReadyForSampling() const noexcept { return m_currentLayout == vk::ImageLayout::eShaderReadOnlyOptimal; }

    private:
        VulkanMemory* m_allocator = nullptr;
        VkImage m_image = VK_NULL_HANDLE;
        VmaAllocation m_allocation = VK_NULL_HANDLE;
        vk::raii::ImageView m_imageView{ nullptr };
        vk::Format m_vkFormat = vk::Format::eUndefined;
        vk::ImageLayout m_currentLayout = vk::ImageLayout::eUndefined;
    };
}
