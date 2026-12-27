#include "pch.h"
#include "VulkanSwapchain.h"
#include <Engine/Window.h>
#include <GLFW/glfw3.h> // temp
#include "Graphics/backend/Vulkan/Device/VulkanPhysicalDevice.h"
#include "Graphics/backend/Vulkan/Device/VulkanLogicalDevice.h"
#include "Graphics/backend/Vulkan/Device/VulkanSurface.h"
#include "Graphics/core/GraphicsCore.h"
#include <Engine/Log.h>

namespace Zero 
{
	VulkanSwapchain::VulkanSwapchain(VulkanLogicalDevice* device, VulkanPhysicalDevice* physicalDevice,
        VulkanSurface* surface, Window* window, PresentModePolicy policy)
        : m_Device(device), m_PhysicalDevice(physicalDevice), m_Surface(surface), m_window(window)
	{
		const auto surfaceCapabilities = m_PhysicalDevice->Get().getSurfaceCapabilitiesKHR(*m_Surface->Get());
		const vk::Extent2D extent = chooseSwapExtent(surfaceCapabilities);
		createSwapChain(policy, surfaceCapabilities, extent);
		createImageViews();
	}

    bool VulkanSwapchain::recreateSwapChain(PresentModePolicy policy)
    {
        const auto surfaceCapabilities = m_PhysicalDevice->Get().getSurfaceCapabilitiesKHR(*m_Surface->Get());
        const vk::Extent2D extent = chooseSwapExtent(surfaceCapabilities);
        if (extent.width == 0 || extent.height == 0)
            return false;

        m_Device->Get().waitIdle();

        vk::raii::SwapchainKHR oldSwapchain = std::move(m_Swapchain);
        m_Swapchain = nullptr;
        m_ImageViews.clear();

        createSwapChain(policy, surfaceCapabilities, extent, *oldSwapchain);
        createImageViews();
        return true;
    }

    void VulkanSwapchain::cleanupSwapChain()
    {
        m_ImageViews.clear();
        m_Swapchain = nullptr;
    }

    void VulkanSwapchain::createSwapChain(PresentModePolicy policy, const vk::SurfaceCapabilitiesKHR& surfaceCapabilities, vk::Extent2D extent, vk::SwapchainKHR oldSwapchain)
	{
        vk::SurfaceFormatKHR surfaceFormat = chooseSurfaceFormat(m_PhysicalDevice->Get().getSurfaceFormatsKHR(*m_Surface->Get()));

        m_ImageFormat = surfaceFormat.format;
        m_ColorSpace = surfaceFormat.colorSpace;
        m_Extent = extent;

        // Request triple buffering when possible
        // Ensures at least 3 images unless the surface requires more
        uint32_t imageCount = std::max(
            MAX_FRAMES_IN_FLIGHT + 1u,
            surfaceCapabilities.minImageCount
        );

        // Clamp to maxImageCount if defined
        // maxImageCount == 0 means no upper limit
        if (surfaceCapabilities.maxImageCount > 0
            && imageCount > surfaceCapabilities.maxImageCount)
        {
            imageCount = surfaceCapabilities.maxImageCount;
        }

        m_PresentMode = chooseSwapChainPresentMode(m_PhysicalDevice->Get().getSurfacePresentModesKHR(*m_Surface->Get()), policy);

        vk::ImageUsageFlags imageUsage = vk::ImageUsageFlagBits::eColorAttachment;
        m_canCapture = bool(surfaceCapabilities.supportedUsageFlags & vk::ImageUsageFlagBits::eTransferSrc);
        if (m_canCapture)
            imageUsage |= vk::ImageUsageFlagBits::eTransferSrc;

        vk::SwapchainCreateInfoKHR swapChainCreateInfo{};
        swapChainCreateInfo
            .setFlags(vk::SwapchainCreateFlagsKHR())
            .setSurface(*m_Surface->Get())
            .setMinImageCount(imageCount)
            .setImageFormat(m_ImageFormat)
            .setImageColorSpace(m_ColorSpace)
            .setImageExtent(m_Extent)
            .setImageArrayLayers(1) // unless developing a stereoscopic 3D application
            .setImageUsage(imageUsage)
            .setImageSharingMode(vk::SharingMode::eExclusive)
            .setPreTransform(surfaceCapabilities.currentTransform)
            .setCompositeAlpha(vk::CompositeAlphaFlagBitsKHR::eOpaque)
            .setPresentMode(m_PresentMode)
            .setClipped(vk::True)
            .setOldSwapchain(oldSwapchain)
            ;

        uint32_t graphicsFamilyIndex = m_Device->GetFamilyGraphicsIndex();
        uint32_t presentFamilyIndex = m_Device->GetFamilyPresentIndex();
        uint32_t queueFamilyIndices[] = { graphicsFamilyIndex, presentFamilyIndex };

        if (graphicsFamilyIndex != presentFamilyIndex) {
            swapChainCreateInfo.imageSharingMode = vk::SharingMode::eConcurrent;
            swapChainCreateInfo.queueFamilyIndexCount = 2;
            swapChainCreateInfo.pQueueFamilyIndices = queueFamilyIndices;
        }
        else {
            swapChainCreateInfo.imageSharingMode = vk::SharingMode::eExclusive;
            swapChainCreateInfo.queueFamilyIndexCount = 0; // Optional
            swapChainCreateInfo.pQueueFamilyIndices = nullptr; // Optional
        }

        m_Swapchain = vk::raii::SwapchainKHR(m_Device->Get(), swapChainCreateInfo);
        m_Images = m_Swapchain.getImages();
        ZERO_CORE_INFO("Swapchain created: {}x{}, presentMode={}, imageCount={}",
            m_Extent.width, m_Extent.height, vk::to_string(m_PresentMode), m_Images.size());
	}

    void VulkanSwapchain::createImageViews()
    {
        m_ImageViews.clear();
        m_ImageViews.reserve(m_Images.size());

        vk::ImageUsageFlags viewUsage = vk::ImageUsageFlagBits::eColorAttachment;
        if (m_canCapture)
            viewUsage |= vk::ImageUsageFlagBits::eTransferSrc;

        for (size_t i = 0; i < m_Images.size(); ++i)
        {
            vk::ImageViewUsageCreateInfo usageInfo{};
            usageInfo.setUsage(viewUsage);

            vk::ImageViewCreateInfo createInfo{};

            createInfo
                .setPNext(&usageInfo)
                .setImage(m_Images[i])
                .setViewType(vk::ImageViewType::e2D)
                .setFormat(m_ImageFormat)
                .setComponents(vk::ComponentMapping{
                    vk::ComponentSwizzle::eIdentity,
                    vk::ComponentSwizzle::eIdentity,
                    vk::ComponentSwizzle::eIdentity,
                    vk::ComponentSwizzle::eIdentity
                    })
                .setSubresourceRange(vk::ImageSubresourceRange{
                    vk::ImageAspectFlagBits::eColor,
                    0,  // baseMipLevel
                    1,  // levelCount
                    0,  // baseArrayLayer
                    1   // layerCount
                    });

            m_ImageViews.emplace_back(m_Device->Get(), createInfo);
        }
    }

    vk::SurfaceFormatKHR VulkanSwapchain::chooseSurfaceFormat(const std::vector<vk::SurfaceFormatKHR>& avaibleFormats)
    {
        // Search for the preferred 8-bit BGRA format with sRGB encoding
        // This ensures proper gamma-correct rendering and presentation
        for (const auto& availableFormat : avaibleFormats)
        {
            if (availableFormat.format == vk::Format::eB8G8R8A8Srgb &&
                availableFormat.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear)
            {
                return availableFormat;
            }
        }

        ZERO_CORE_WARN("Defaulted");

        // Vulkan always gurantees at least one value for swapchain creation
        return avaibleFormats[0];
    }

    vk::PresentModeKHR VulkanSwapchain::chooseSwapChainPresentMode(const std::vector<vk::PresentModeKHR>& availablePresentModes, PresentModePolicy policy)
    {
        auto isSupported = [&](vk::PresentModeKHR mode) {
            for (const auto& available : availablePresentModes)
            {
                if (available == mode) return true;
            }
            return false;
        };

        if (policy == PresentModePolicy::Mailbox)
        {
            if (isSupported(vk::PresentModeKHR::eMailbox)) return vk::PresentModeKHR::eMailbox;
            if (isSupported(vk::PresentModeKHR::eImmediate)) return vk::PresentModeKHR::eImmediate;
        }
        else if (policy == PresentModePolicy::Immediate)
        {
            if (isSupported(vk::PresentModeKHR::eImmediate)) return vk::PresentModeKHR::eImmediate;
        }

        return vk::PresentModeKHR::eFifo; // fifo is the only guaranteed
    }

    vk::Extent2D VulkanSwapchain::chooseSwapExtent(const vk::SurfaceCapabilitiesKHR& capabilities)
    {
        // The size is fixed by the window system (Wayland, Android, or exclusive fullscreen)
        // Vulkan requires using this exact extent, and the application cannot override it.
        if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max())
        {
            return capabilities.currentExtent;
        }

        // Otherwise, the surface allows the application to choose the swapchain extent
        // Query the current framebuffer size from the window system
        auto [width, height] = m_window->GetFrameBufferSize();
        if (width <= 0 || height <= 0)
        {
            return { 0u, 0u };
        }

        // Vulkan enforces limits defined in minImageExtent and MaxImageExtent
        // Clamp to valid values preventing swapchain creation failure or validation erros
        return {
            std::clamp<uint32_t>(static_cast<uint32_t>(width), capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
            std::clamp<uint32_t>(static_cast<uint32_t>(height), capabilities.minImageExtent.height, capabilities.maxImageExtent.height)
        };
    }
}
