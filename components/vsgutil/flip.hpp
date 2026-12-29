#ifndef VSGOPENMW_VSGUTIL_FLIP_H
#define VSGOPENMW_VSGUTIL_FLIP_H

#include <vsg/core/Data.h>

namespace vsgUtil
{
    /*
     * Turns an image upside down, with all its mip levels. Volumes and compressed formats other than BC1-BC5 stay as
     * they are, the result is false then.
     */
    bool flipVertically(vsg::Data& image);
}

#endif
