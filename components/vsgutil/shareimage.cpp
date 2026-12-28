#include "shareimage.hpp"

#include <mutex>
#include <string>
#include <unordered_map>

#include <vsg/core/observer_ptr.h>
#include <vsg/io/Options.h>
#include <vsg/state/ImageInfo.h>

#include <components/misc/stringops.hpp>

#include "mipmaps.hpp"

namespace vsgUtil
{
    namespace
    {
        // Generate mipmaps for images that come without them. Vulkan only guarantees the blits this needs for 8 bit
        // RGBA and BGRA.
        bool canGenerateMipmaps(VkFormat format)
        {
            switch (format)
            {
                case VK_FORMAT_R8G8B8A8_UNORM:
                case VK_FORMAT_R8G8B8A8_SRGB:
                case VK_FORMAT_B8G8R8A8_UNORM:
                case VK_FORMAT_B8G8R8A8_SRGB:
                    return true;
                default:
                    return false;
            }
        }

        // Model textures that are still alive, by file name
        std::mutex sTextureImagesMutex;
        std::unordered_map<std::string, vsg::observer_ptr<vsg::Image>> sTextureImages;

        // Smaller images keep their pixels
        constexpr size_t sReleaseMinBytes = 64 * 1024;

        vsg::ref_ptr<vsg::ImageInfo> imageInfoFor(
            vsg::ref_ptr<vsg::SharedObjects> sharedObjects, vsg::ref_ptr<vsg::Sampler>& sampler, vsg::ref_ptr<vsg::Image> image)
        {
            share_if(sharedObjects, sampler);
            auto imageView = vsg::ImageView::create(image);
            share_if(sharedObjects, imageView);
            auto imageInfo = vsg::ImageInfo::create(sampler, imageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            share_if(sharedObjects, imageInfo);
            return imageInfo;
        }
    }

    vsg::ref_ptr<vsg::Image> findTextureImage(const std::string& textureFile)
    {
        std::lock_guard lock(sTextureImagesMutex);
        const auto found = sTextureImages.find(Misc::StringUtils::lowerCase(textureFile));
        if (found == sTextureImages.end())
            return {};
        auto image = found->second.ref_ptr();
        if (!image)
            sTextureImages.erase(found);
        return image;
    }

    vsg::ref_ptr<vsg::DescriptorImage> sharedDescriptorImage(vsg::ref_ptr<vsg::SharedObjects> sharedObjects,
        vsg::ref_ptr<vsg::Sampler>& sampler, vsg::ref_ptr<vsg::Image> image, uint32_t dstBinding)
    {
        auto descriptor = vsg::DescriptorImage::create(imageInfoFor(sharedObjects, sampler, image), dstBinding);
        share_if(sharedObjects, descriptor);
        return descriptor;
    }

    vsg::ref_ptr<vsg::DescriptorImage> sharedTextureDescriptorImage(vsg::ref_ptr<vsg::SharedObjects> sharedObjects,
        vsg::ref_ptr<vsg::Sampler>& sampler, vsg::ref_ptr<vsg::Data> data, uint32_t dstBinding,
        const std::string& textureFile)
    {
        // Another thread may have been faster
        if (auto image = findTextureImage(textureFile))
            return sharedDescriptorImage(sharedObjects, sampler, image, dstBinding);
        if (auto withMipmaps = addMipmaps(*data))
            data = withMipmaps;
        auto descriptor = sharedDescriptorImage(sharedObjects, sampler, data, dstBinding);
        vsg::ref_ptr<vsg::Image> image = descriptor->imageInfoList[0]->imageView->image;
        if (image->data == data && data->dataPointer() && data->dataSize() >= sReleaseMinBytes)
            data->properties.dataVariance = vsg::STATIC_DATA_UNREF_AFTER_TRANSFER;
        std::lock_guard lock(sTextureImagesMutex);
        sTextureImages[Misc::StringUtils::lowerCase(textureFile)] = vsg::observer_ptr<vsg::Image>(image);
        return descriptor;
    }

    vsg::ref_ptr<vsg::ImageInfo> sharedImageInfo(vsg::ref_ptr<vsg::SharedObjects> sharedObjects, vsg::ref_ptr<vsg::Sampler>& sampler, vsg::ref_ptr<vsg::Data> data)
    {
        share_if(sharedObjects, sampler);

        auto image = vsg::Image::create(data);
        image->usage |= (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (data->properties.mipLevels <= 1 && canGenerateMipmaps(image->format))
        {
            image->mipLevels = vsg::computeNumMipMapLevels(data, sampler);
            if (image->mipLevels > 1)
                image->usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }
        share_if(sharedObjects, image);

        auto imageView = vsg::ImageView::create(image);
        share_if(sharedObjects, imageView);

        auto imageInfo = vsg::ImageInfo::create(sampler, imageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        share_if(sharedObjects, imageInfo);
        return imageInfo;
    }

    vsg::ref_ptr<vsg::DescriptorImage> sharedDescriptorImage(vsg::ref_ptr<vsg::SharedObjects> sharedObjects, vsg::ref_ptr<vsg::Sampler>& sampler, vsg::ref_ptr<vsg::Data> data, uint32_t dstBinding)
    {
        auto imageInfo = sharedImageInfo(sharedObjects, sampler, data);
        auto descriptor = vsg::DescriptorImage::create(imageInfo, dstBinding);
        share_if(sharedObjects, descriptor);
        return descriptor;
    }
}
