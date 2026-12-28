#ifndef VSGOPENMW_VSGADAPTERS_NIF_OPTIMIZE_H
#define VSGOPENMW_VSGADAPTERS_NIF_OPTIMIZE_H

#include <vsg/nodes/Group.h>

namespace vsgAdapters
{
    // Optimizes a static model like SceneUtil::Optimizer: applies transforms to the vertices, removes needless
    // groups and merges neighbouring meshes with the same state. Transparent meshes aren't merged, because they are
    // sorted by distance. Must not be used for models with controllers, bones, particles, placeholders or
    // billboards.
    void optimizeStatic(vsg::Group::Children& nodes);
}

#endif
