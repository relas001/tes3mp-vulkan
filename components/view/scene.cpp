#include "scene.hpp"

#include <vsg/maths/transform.h>

#include <components/pipeline/viewbindings.hpp>

namespace View
{
    Scene::Scene()
        : DynamicDescriptorValue<Pipeline::Data::Scene>(Pipeline::Descriptors::VIEW_SCENE_BINDING)
    {
        auto& v = value();
        v.time = 0;
        v.fogStart = v.fogScale = 0;
        v.reflections = 0;
        v.refractionInvProjection = vsg::mat4();
        v.waterOrigin = vsg::vec4(0, 0, 0, 0);
        v.playerPos = vsg::vec4(0, 0, 0, 0);
        v.lightBoundsMultiplier = 0;
        v.maxLights = 0;
        v.clipRadius = 0;
        v.lodBias = 0;
        v.shadowDistance = 0;
        v.solidAlpha = 0;
        v.sunDisc = 2;
    }

    void Scene::setLightPosition(const vsg::vec3& pos, const vsg::mat4& invView)
    {
        // Only rotate it, vec3 * mat4 would treat the direction as a point
        const auto d = vsg::normalize(pos);
        const vsg::vec3 viewDir(d.x * invView[0][0] + d.y * invView[0][1] + d.z * invView[0][2],
            d.x * invView[1][0] + d.y * invView[1][1] + d.z * invView[1][2],
            d.x * invView[2][0] + d.y * invView[2][1] + d.z * invView[2][2]);
        value().lightViewPos = vsg::vec4(vsg::normalize(viewDir), 0);
        dirty();
    }
}
