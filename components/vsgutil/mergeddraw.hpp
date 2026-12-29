#ifndef VSGOPENMW_VSGUTIL_MERGEDDRAW_H
#define VSGOPENMW_VSGUTIL_MERGEDDRAW_H

#include <cstdint>
#include <vector>

#include <vsg/maths/sphere.h>
#include <vsg/nodes/VertexIndexDraw.h>

namespace vsgUtil
{
    // The meshes of several objects in the same buffers. Only the objects that can be seen are drawn.
    class MergedDraw : public vsg::Inherit<vsg::VertexIndexDraw, MergedDraw>
    {
    public:
        struct Part
        {
            vsg::dsphere bound;
            uint32_t indexEnd; // it begins where the part before it ends
        };
        std::vector<Part> parts;

        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override;
    };
}

#endif
