#ifndef VSGOPENMW_VSGUTIL_SHAREDOBJECTS_H
#define VSGOPENMW_VSGUTIL_SHAREDOBJECTS_H

#include <vsg/io/Options.h>
#include <vsg/utils/SharedObjects.h>

namespace vsgUtil
{
    // vsg::SharedObjects::prune() destroys the unused objects while it holds the lock. With many textures that takes
    // long enough to stop the main thread when it loads something. Here only the search needs the lock.
    class SharedObjects : public vsg::Inherit<vsg::SharedObjects, SharedObjects>
    {
    public:
        // Destroys the objects nobody else refers to
        void releaseUnused();
    };

    void releaseUnused(const vsg::ref_ptr<const vsg::Options>& options);
}

#endif
