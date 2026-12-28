#ifndef VSGOPENMW_VSGUTIL_SCENEGENERATION_H
#define VSGOPENMW_VSGUTIL_SCENEGENERATION_H

#include <cstdint>

namespace vsgUtil
{
    // Goes up with every beforeSceneChange(). For caches that depend on what is attached deep inside an object.
    uint64_t sceneGeneration();
}

#endif
