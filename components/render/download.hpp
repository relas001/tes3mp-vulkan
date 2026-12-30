#ifndef VSGOPENMW_RENDER_DOWNLOAD_H
#define VSGOPENMW_RENDER_DOWNLOAD_H

#include <optional>

#include <vsg/vk/Context.h>
#include <vsg/vk/Semaphore.h>

namespace Render
{
    // For buffers that the processor reads. It reads cached memory many times faster than the first host visible type.
    VkMemoryPropertyFlags readbackMemoryProperties(vsg::Device* device, uint32_t memoryTypeBits);

    std::pair<vsg::ref_ptr<vsg::Commands>, vsg::ref_ptr<vsg::Image>> createDownloadCommands(
        vsg::Device* device, vsg::ref_ptr<vsg::Image> srcImage, VkRect2D srcRect, VkFormat srcImageFormat,
        VkImageLayout srcImageLayout, std::optional<VkExtent2D> dstExtent = {});

    bool mapAndCopy(
        vsg::Device* device, vsg::ref_ptr<vsg::Image> dstImage, vsg::ref_ptr<vsg::Data> out_data);

    // If the image has been acquired from a swapchain, "available" is the semaphore that is signaled when it's ready. It
    // will be signaled again afterwards.
    vsg::ref_ptr<vsg::Data> download(vsg::Device* device, vsg::ref_ptr<vsg::Image> srcImage, VkRect2D srcRect,
        VkFormat srcImageFormat, VkImageLayout srcImageLayout, const vsg::Semaphore* available = nullptr);
}

#endif
