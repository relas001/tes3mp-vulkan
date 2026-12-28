#include "readimage.hpp"

#include <stdexcept>

#include <vsg/io/read.h>
#include <vsg/utils/SharedObjects.h>

#include "resourcepath.hpp"

namespace vsgUtil
{
    vsg::ref_ptr<vsg::Data> readImage(const std::string& path, vsg::ref_ptr<const vsg::Options> options)
    {
        if (auto data = readOptionalImage(path, options))
            return data;
        throw std::runtime_error("!readImage(\"" + path + "\")");
    }

    VkFormat withoutSrgb(VkFormat format)
    {
        switch (format)
        {
            case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
            case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
            case VK_FORMAT_R8G8B8_SRGB: return VK_FORMAT_R8G8B8_UNORM;
            case VK_FORMAT_B8G8R8_SRGB: return VK_FORMAT_B8G8R8_UNORM;
            case VK_FORMAT_R8G8_SRGB: return VK_FORMAT_R8G8_UNORM;
            case VK_FORMAT_R8_SRGB: return VK_FORMAT_R8_UNORM;
            case VK_FORMAT_BC1_RGB_SRGB_BLOCK: return VK_FORMAT_BC1_RGB_UNORM_BLOCK;
            case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
            case VK_FORMAT_BC2_SRGB_BLOCK: return VK_FORMAT_BC2_UNORM_BLOCK;
            case VK_FORMAT_BC3_SRGB_BLOCK: return VK_FORMAT_BC3_UNORM_BLOCK;
            case VK_FORMAT_BC7_SRGB_BLOCK: return VK_FORMAT_BC7_UNORM_BLOCK;
            default: return format;
        }
    }

    vsg::ref_ptr<vsg::Data> readOptionalImage(const std::string& path, vsg::ref_ptr<const vsg::Options> options)
    {
        auto data = vsg::read_cast<vsg::Data>(toPath(path), options);
        // The cached image has already dropped its pixels after the upload (see sharedTextureDescriptorImage), so
        // read the file again
        if (data && data->properties.dataVariance == vsg::STATIC_DATA_UNREF_AFTER_TRANSFER && !data->dataPointer())
        {
            auto uncached = vsg::Options::create(*options);
            uncached->sharedObjects = nullptr;
            data = vsg::read_cast<vsg::Data>(toPath(path), uncached);
        }
        if (data)
            data->properties.format = withoutSrgb(data->properties.format);
        return data;
    }
}
