#include "lighteffect.hpp"

#include <cmath>

#include <vsg/nodes/Group.h>

#include <components/misc/constants.hpp>
#include <components/view/pointlight.hpp>
#include <components/vsgutil/removechild.hpp>
#include <components/vsgutil/scenechange.hpp>

#include "object.hpp"

namespace
{
    static const std::string lightEffect = "lightfx";
}
namespace MWAnim
{
    void setLightEffect(MWAnim::Object& obj, float magnitude)
    {
        auto auxNode = obj.node();
        auto group = obj.nodeToAddChildrenTo();
        if (magnitude == 0)
        {
            if (!auxNode->getAuxiliary())
                return;
            if (auto light = auxNode->getObject<View::PointLight>(lightEffect))
            {
                vsgUtil::beforeSceneChange("light effect removed");
                vsgUtil::removeChild(group, light);
                auxNode->removeObject(lightEffect);
            }
        }
        else
        {
            auto light = auxNode->getObject<View::PointLight>(lightEffect);
            if (!light)
            {
                vsgUtil::beforeSceneChange("light effect");
                auto l = View::PointLight::create();
                // From all sides, because the light is at the feet of the actor
                l->color = vsg::vec3(0.f, 0.f, 0.f);
                l->ambient = 1.5f;
                auxNode->setObject(lightEffect, l);
                light = l;
                group->addChild(l);
            }
            // One point is one foot. The larger radius only makes the end of the light less obvious.
            light->attenuationRadius = magnitude * std::ceil(Constants::UnitsPerFoot);
            light->intensity = light->attenuationRadius * 3.f;
        }
    }
}
