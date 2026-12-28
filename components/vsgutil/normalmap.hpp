#ifndef VSGOPENMW_VSGUTIL_NORMALMAP_H
#define VSGOPENMW_VSGUTIL_NORMALMAP_H

#include <vsg/core/Data.h>

namespace vsgUtil
{
    /*
     * Some texture packs have other pictures with the name of a normal map. In a real one the average color points
     * away from the surface, so blue is high and the others are close to the middle. Formats that aren't known here
     * are accepted.
     */
    bool plausibleNormalMap(const vsg::Data& data);
}

#endif
