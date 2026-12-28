#include "download.hpp"

#include <iostream>
#include <limits>

#include <vsg/commands/BlitImage.h>
#include <vsg/commands/Commands.h>
#include <vsg/commands/CopyImage.h>
#include <vsg/commands/PipelineBarrier.h>
#include <vsg/vk/CommandBuffer.h>
#include <vsg/vk/CommandPool.h>
#include <vsg/vk/Fence.h>
#include <vsg/vk/Queue.h>

#include <components/vsgutil/image.hpp>

namespace Render
{
    namespace
    {
        // The CPU reads cached memory many times faster than the first host visible type
        VkMemoryPropertyFlags readbackMemoryProperties(vsg::Device* device, uint32_t memoryTypeBits)
        {
            const VkMemoryPropertyFlags coherent
                = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            const VkMemoryPropertyFlags cached = coherent | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
            VkPhysicalDeviceMemoryProperties memoryProperties;
            vkGetPhysicalDeviceMemoryProperties(*device->getPhysicalDevice(), &memoryProperties);
            for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
            {
                if ((memoryTypeBits & (1u << i)) && (memoryProperties.memoryTypes[i].propertyFlags & cached) == cached)
                    return cached;
            }
            return coherent;
        }

        bool submit(vsg::Device* device, const vsg::Commands& commands, const vsg::Semaphore* available)
        {
            const int queueFamily = device->getPhysicalDevice()->getQueueFamily(VK_QUEUE_GRAPHICS_BIT);
            auto commandPool = vsg::CommandPool::create(device, queueFamily);
            auto commandBuffer = commandPool->allocate();
            VkCommandBufferBeginInfo beginInfo{};
            beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(*commandBuffer, &beginInfo);
            commands.record(*commandBuffer);
            vkEndCommandBuffer(*commandBuffer);

            VkSubmitInfo submitInfo{};
            submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submitInfo.commandBufferCount = 1;
            submitInfo.pCommandBuffers = commandBuffer->data();
            const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            if (available)
            {
                submitInfo.waitSemaphoreCount = 1;
                submitInfo.pWaitSemaphores = available->data();
                submitInfo.pWaitDstStageMask = &waitStage;
                submitInfo.signalSemaphoreCount = 1;
                submitInfo.pSignalSemaphores = available->data();
            }
            auto fence = vsg::Fence::create(device);
            return device->getQueue(queueFamily)->submit(submitInfo, fence) == VK_SUCCESS
                && fence->wait(std::numeric_limits<uint64_t>::max()) == VK_SUCCESS;
        }
    }

    std::pair<vsg::ref_ptr<vsg::Commands>, vsg::ref_ptr<vsg::Image>> createDownloadCommands(
        vsg::Device* device, vsg::ref_ptr<vsg::Image> srcImage, VkRect2D srcRect,
        VkFormat srcImageFormat, VkImageLayout srcImageLayout, std::optional<VkExtent2D> optional_dstExtent)
    {
        auto targetImageFormat = srcImageFormat;
        auto dstExtent = srcRect.extent;
        if (optional_dstExtent)
            dstExtent = *optional_dstExtent;

        //
        // 1) Check to see of Blit is supported.
        //
        auto physicalDevice = device->getPhysicalDevice();
        VkFormatProperties srcFormatProperties;
        vkGetPhysicalDeviceFormatProperties(*(physicalDevice), srcImageFormat, &srcFormatProperties);

        VkFormatProperties destFormatProperties;
        vkGetPhysicalDeviceFormatProperties(*(physicalDevice), targetImageFormat, &destFormatProperties);

        bool supportsBlit = ((srcFormatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) != 0)
            && ((destFormatProperties.linearTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0);

        //
        // 2) create image to write to
        //
        auto dstImage = vsgUtil::createImage(targetImageFormat, dstExtent, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        dstImage->tiling = VK_IMAGE_TILING_LINEAR;
        dstImage->compile(device);

        const auto memoryRequirements = dstImage->getMemoryRequirements(device->deviceID);
        auto deviceMemory = vsg::DeviceMemory::create(device, memoryRequirements,
            readbackMemoryProperties(device, memoryRequirements.memoryTypeBits));
        dstImage->bind(deviceMemory, 0);

        //
        // 3) create commands
        auto commands = vsg::Commands::create();

        // 3.a) transition dstImage to transfer destination initialLayout
        auto transitiondstImageToDestinationLayoutBarrier
            = vsg::ImageMemoryBarrier::create(0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, dstImage,
                VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

        // 3.b) transition image from current to transfer source initialLayout
        auto transitionsrcImageToTransferSourceLayoutBarrier
            = vsg::ImageMemoryBarrier::create(VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, srcImageLayout,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, srcImage,
                VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

        auto cmd_transitionForTransferBarrier
            = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                transitiondstImageToDestinationLayoutBarrier, transitionsrcImageToTransferSourceLayoutBarrier);

        commands->addChild(cmd_transitionForTransferBarrier);

        if (supportsBlit)
        {
            // 3.c.1) if blit using VkCmdBlitImage
            VkImageBlit region{};
            region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.srcSubresource.layerCount = 1;
            region.srcOffsets[0] = {
                static_cast<int32_t>(srcRect.offset.x),
                static_cast<int32_t>(srcRect.offset.y),
                0 };
            region.srcOffsets[1] = {
                static_cast<int32_t>(srcRect.offset.x + srcRect.extent.width),
                static_cast<int32_t>(srcRect.offset.y + srcRect.extent.height),
                1 };

            region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.dstSubresource.layerCount = 1;
            region.dstOffsets[0] = { 0, 0, 0 };
            region.dstOffsets[1] = {
                static_cast<int32_t>(dstExtent.width),
                static_cast<int32_t>(dstExtent.height),
                1 };

            auto blitImage = vsg::BlitImage::create();
            blitImage->srcImage = srcImage;
            blitImage->srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            blitImage->dstImage = dstImage;
            blitImage->dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            blitImage->regions = { region };
            blitImage->filter = VK_FILTER_NEAREST; //;

            commands->addChild(blitImage);
        }
        else
        {
            // 3.c.2) else use VkCmdCopyImage
            VkImageCopy region{};
            region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.srcSubresource.layerCount = 1;
            region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.dstSubresource.layerCount = 1;
            region.srcOffset = { srcRect.offset.x, srcRect.offset.y, 0 };
            region.extent
                = { std::min(srcRect.extent.width, dstExtent.width), std::min(srcRect.extent.height, dstExtent.height), 1 };

            auto copyImage = vsg::CopyImage::create();
            copyImage->srcImage = srcImage;
            copyImage->srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            copyImage->dstImage = dstImage;
            copyImage->dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            copyImage->regions = { region };

            commands->addChild(copyImage);
        }

        // 3.d) transition destinate image from transfer destination layout to general layout to enable mapping to image
        // DeviceMemory
        auto transitiondstImageToMemoryReadBarrier
            = vsg::ImageMemoryBarrier::create(VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, dstImage, VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

        // 3.e) transition source image back
        auto transitionsrcImageBackBarrier = vsg::ImageMemoryBarrier::create(VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_MEMORY_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, srcImageLayout, VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED, srcImage, VkImageSubresourceRange{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 });

        auto cmd_transitionFromTransferBarrier = vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, transitiondstImageToMemoryReadBarrier,
            transitionsrcImageBackBarrier);

        commands->addChild(cmd_transitionFromTransferBarrier);
        return { commands, dstImage };
    }

    bool mapAndCopy(
        vsg::Device* device, vsg::ref_ptr<vsg::Image> dstImage, vsg::ref_ptr<vsg::Data> out_data)
    {
        if (out_data->properties.format != dstImage->format)
        {
            return false;
        }

        //
        // 4) map image and copy
        //
        VkImageSubresource subResource{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };
        VkSubresourceLayout subResourceLayout;
        vkGetImageSubresourceLayout(*device, dstImage->vk(device->deviceID), &subResource, &subResourceLayout);

        auto deviceMemory = dstImage->getDeviceMemory(device->deviceID);

        // Map the buffer memory that will automatically unmap itself on destruction.
        auto w = dstImage->extent.width;
        auto h = dstImage->extent.height;
        auto mappedData = vsg::MappedData<vsg::ubyteArray>::create(deviceMemory, subResourceLayout.offset, 0,
            vsg::Data::Properties{ dstImage->format }, subResourceLayout.rowPitch * h);
        for (uint32_t row = 0; row < h; ++row)
            std::memcpy(out_data->dataPointer(row * w), mappedData->dataPointer(row * subResourceLayout.rowPitch),
                w * out_data->properties.stride);
        return true;
    }

    vsg::ref_ptr<vsg::Data> download(vsg::Device* device, vsg::ref_ptr<vsg::Image> srcImage, VkRect2D srcRect,
        VkFormat srcImageFormat, VkImageLayout srcImageLayout, const vsg::Semaphore* available)
    {
        auto [commands, dstImage] = createDownloadCommands(device, srcImage, srcRect, srcImageFormat, srcImageLayout);
        if (!submit(device, *commands, available))
            return {};

        vsg::ref_ptr<vsg::Data> array;
        switch (dstImage->format)
        {
            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_B8G8R8A8_UNORM:
            {
                array = vsg::ubvec4Array2D::create(
                    dstImage->extent.width, dstImage->extent.height, vsg::Data::Properties(dstImage->format));
                break;
            }
            case VK_FORMAT_R8G8B8_UNORM:
            case VK_FORMAT_B8G8R8_UNORM:
            {
                array = vsg::ubvec3Array2D::create(
                    dstImage->extent.width, dstImage->extent.height, vsg::Data::Properties(dstImage->format));
                break;
            }
            default:
                std::cerr << "!download(VkFormat=" << dstImage->format << ")" << std::endl;
                return {};
        }

        mapAndCopy(device, dstImage, array);
        return array;
    }
}
