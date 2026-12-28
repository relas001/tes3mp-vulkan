#ifndef VSGOPENMW_VSGUTIL_MIPMAPS_H
#define VSGOPENMW_VSGUTIL_MIPMAPS_H

#include <vsg/core/Data.h>

namespace vsgUtil
{
    /*
     * Adds mipmaps to a compressed image (BC1-BC3) that comes without them. The GPU can only generate them for images
     * without compression. Returns nothing for all other images.
     */
    vsg::ref_ptr<vsg::Data> addMipmaps(const vsg::Data& image);
}

#endif
