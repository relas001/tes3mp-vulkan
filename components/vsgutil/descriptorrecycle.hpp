#ifndef VSGOPENMW_VSGUTIL_DESCRIPTORRECYCLE_H
#define VSGOPENMW_VSGUTIL_DESCRIPTORRECYCLE_H

namespace vsg
{
    // Added by our VSG patch, see DescriptorPool.cpp. Called once per frame: a released descriptor set is only
    // reused when no frame in flight can use it any more.
    void descriptorRecycleAdvanceFrame();
}

#endif
