#ifndef VSGOPENMW_VSGUTIL_TRIANGLEORDER_H
#define VSGOPENMW_VSGUTIL_TRIANGLEORDER_H

#include <cstdint>
#include <vector>

#include <vsg/core/Array.h>

namespace vsgUtil
{
    // Puts triangles with common vertices next to each other. Graphics cards remember the last few vertices, so they
    // run the vertex shader less often then. Only the order changes, not the picture.
    // The method is "Linear-Speed Vertex Cache Optimisation" by Tom Forsyth.
    void sortTriangles(std::vector<uint32_t>& indices, uint32_t vertexCount);

    // The same for a mesh. If two of its triangles are in the same place, the first one is visible, so nothing is
    // changed then.
    void sortTriangles(vsg::ushortArray& indices, const vsg::vec3Array& vertices);
}

#endif
