#include "pch.h"
#include "VulkanSyncObjects.h"
#include "Graphics/core/GraphicsCore.h"
#include "Graphics/backend/Vulkan/Device/VulkanLogicalDevice.h"
#include "Graphics/backend/Vulkan/Swapchain/VulkanSwapchain.h"

namespace Zero 
{
	VulkanSyncObjects::VulkanSyncObjects(VulkanLogicalDevice* device, VulkanSwapchain* swapchain)
        : m_device(device), m_swapchain(swapchain) 
    {
        createSyncObjetcs();
    }

    void VulkanSyncObjects::recreateSyncObjects()
    {
        m_presentCompletedSemaphores.clear();
        m_renderFinishedSemaphores.clear();
        m_inFlightFences.clear();
        m_imageLastEpochs.clear();
        createSyncObjetcs();
    }

    void VulkanSyncObjects::createSyncObjetcs()
	{
        uint32_t imageCount = m_swapchain->GetImages().size();

        // Tracks the last submitted GPU epoch using each swapchain image (immune to recycled fence handles).
        m_imageLastEpochs.resize(imageCount, 0);

        // Per-image resources
        for (uint32_t i = 0; i < imageCount; i++)
        {
            m_renderFinishedSemaphores.emplace_back(m_device->Get(), vk::SemaphoreCreateInfo());
        }

        // Per-frame resources
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
        {
            m_presentCompletedSemaphores.emplace_back(m_device->Get(), vk::SemaphoreCreateInfo());

            vk::FenceCreateInfo fenceInfo{};
            fenceInfo.flags = vk::FenceCreateFlagBits::eSignaled;

            m_inFlightFences.emplace_back(m_device->Get(), fenceInfo);
        }
	}

}
