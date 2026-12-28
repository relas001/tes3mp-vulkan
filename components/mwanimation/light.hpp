#ifndef VSGOPENMW_MWANIMATION_LIGHT_H
#define VSGOPENMW_MWANIMATION_LIGHT_H

#include <vsg/nodes/Group.h>

#include <components/animation/controllers.hpp>

namespace ESM
{
    class Light;
}
namespace View
{
    class PointLight;
}
namespace MWAnim
{
    // attachLight is the node for the light if it moves with a part of the model. Otherwise the light is added to fallback,
    // at the position from the model file.
    View::PointLight* addLight(vsg::Group* attachLight, vsg::Group* fallback, vsg::Node* model, const ESM::Light& light,
        Anim::Controllers& controllers);
}

#endif
