#include "distancelod.hpp"

#include <algorithm>

#include <vsg/app/RecordTraversal.h>
#include <vsg/vk/State.h>

namespace vsgUtil
{
    DistanceLOD::DistanceLOD(const DistanceLOD& rhs, const vsg::CopyOp& copyop)
        : Inherit(rhs, copyop)
        , center(rhs.center)
        , ranges(rhs.ranges)
    {
    }

    void DistanceLOD::accept(vsg::RecordTraversal& visitor) const
    {
        // Distance in units of the model
        const vsg::dmat4& modelview = visitor.getState()->modelviewMatrixStack.top();
        const vsg::dvec3 eyeCenter = modelview * center;
        const double scale = vsg::length(vsg::dvec3(modelview[0][0], modelview[0][1], modelview[0][2]));
        const double distance = vsg::length(eyeCenter) / (scale > 0.0 ? scale : 1.0);
        const size_t count = std::min(children.size(), ranges.size());
        for (size_t i = 0; i < count; ++i)
        {
            if (distance >= ranges[i].first && distance < ranges[i].second && children[i])
                children[i]->accept(visitor);
        }
    }
}
