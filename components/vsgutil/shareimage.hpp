#ifndef VSGOPENMW_VSGUTIL_SHAREIMAGE_H
#define VSGOPENMW_VSGUTIL_SHAREIMAGE_H

#include <string>

#include <vsg/state/DescriptorImage.h>
#include <vsg/utils/SharedObjects.h>

#include "share.hpp"

namespace vsgUtil
{
    /*
     * Adapts convenience constructors to SharedObjects.
     */

    vsg::ref_ptr<vsg::ImageInfo> sharedImageInfo(vsg::ref_ptr<vsg::SharedObjects> sharedObjects, vsg::ref_ptr<vsg::Sampler>& sampler, vsg::ref_ptr<vsg::Data> data);

    vsg::ref_ptr<vsg::DescriptorImage> sharedDescriptorImage(vsg::ref_ptr<vsg::SharedObjects> sharedObjects, vsg::ref_ptr<vsg::Sampler>& sampler, vsg::ref_ptr<vsg::Data> data, uint32_t dstBinding=0);

    // Model textures drop their pixels in RAM after the upload to the GPU. A texture that is still alive is found
    // by its file name, so the file doesn't have to be read again.
    vsg::ref_ptr<vsg::Image> findTextureImage(const std::string& textureFile);
    vsg::ref_ptr<vsg::DescriptorImage> sharedDescriptorImage(vsg::ref_ptr<vsg::SharedObjects> sharedObjects,
        vsg::ref_ptr<vsg::Sampler>& sampler, vsg::ref_ptr<vsg::Image> image, uint32_t dstBinding);
    vsg::ref_ptr<vsg::DescriptorImage> sharedTextureDescriptorImage(vsg::ref_ptr<vsg::SharedObjects> sharedObjects,
        vsg::ref_ptr<vsg::Sampler>& sampler, vsg::ref_ptr<vsg::Data> data, uint32_t dstBinding,
        const std::string& textureFile);
}

#endif
