#ifndef VSGOPENMW_VSGUTIL_DISTANCELOD_H
#define VSGOPENMW_VSGUTIL_DISTANCELOD_H

#include <utility>
#include <vector>

#include <vsg/maths/vec3.h>
#include <vsg/nodes/Group.h>

namespace vsgUtil
{
    // NiLODNode: draws the children whose range contains the distance to the camera. Other traversals see all of
    // them.
    class DistanceLOD : public vsg::Inherit<vsg::Group, DistanceLOD>
    {
    public:
        DistanceLOD() = default;
        DistanceLOD(const DistanceLOD& rhs, const vsg::CopyOp& copyop = {});

        vsg::dvec3 center;
        std::vector<std::pair<double, double>> ranges; // per child, [min, max)

        void accept(vsg::RecordTraversal& visitor) const override;
    };
}

#endif
