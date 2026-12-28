#ifndef VSGOPENMW_RENDER_RENDERTEXTURE_H
#define VSGOPENMW_RENDER_RENDERTEXTURE_H

#include <vsg/app/RenderGraph.h>

namespace Render
{
    // The image is left in VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL. The render pass has no dependencies for later uses,
    // so put a barrier behind it.
    std::pair<vsg::ref_ptr<vsg::RenderGraph>, vsg::ref_ptr<vsg::ImageView>> createRenderTexture(vsg::Context& context,
        VkSampleCountFlagBits samples, const VkExtent2D& extent, VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT);
}

#endif
