#include "pch.h"
#include "Graphics/backend/Vulkan/Texture/VulkanTexture.h"
#include "Graphics/backend/Vulkan/VMA/VulkanMemoryAllocator.h"

namespace Zero
{
    VulkanTexture::VulkanTexture(VulkanMemory* allocator,
                                 VkImage image,
                                 VmaAllocation allocation,
                                 vk::raii::ImageView imageView,
                                 vk::Format vkFormat,
                                 const ImageDesc& desc,
                                 uint64_t version)
        : Texture(desc, version)
        , m_allocator(allocator)
        , m_image(image)
        , m_allocation(allocation)
        , m_imageView(std::move(imageView))
        , m_vkFormat(vkFormat)
        , m_currentLayout(vk::ImageLayout::eUndefined)
    {
    }

    VulkanTexture::~VulkanTexture()
    {
        m_imageView.clear();
        if (m_image != VK_NULL_HANDLE && m_allocator && m_allocator->GetAllocator() != VK_NULL_HANDLE)
        {
            vmaDestroyImage(m_allocator->GetAllocator(), m_image, m_allocation);
            m_image = VK_NULL_HANDLE;
            m_allocation = VK_NULL_HANDLE;
        }
    }
}
