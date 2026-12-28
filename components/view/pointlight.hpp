#ifndef VSGOPENMW_VIEW_POINTLIGHT_H
#define VSGOPENMW_VIEW_POINTLIGHT_H

#include <vector>

#include <vsg/lighting/PointLight.h>

namespace View
{
    // The lights of the game, all point lights of the scene are of this class. The intensity is the radius.
    class PointLight : public vsg::Inherit<vsg::PointLight, PointLight>
    {
    public:
        PointLight() = default;
        PointLight(const PointLight& rhs, const vsg::CopyOp& copyop = {})
            : Inherit(rhs, copyop)
            , brightness(rhs.brightness)
            , fade(rhs.fade)
            , ambient(rhs.ambient)
            , attenuationRadius(rhs.attenuationRadius)
            , effectOffset(rhs.effectOffset)
            , visibleSource(rhs.visibleSource)
            , effectOffsets(rhs.effectOffsets)
        {
        }

        vsg::ref_ptr<vsg::Object> clone(const vsg::CopyOp& copyop = {}) const override
        {
            return PointLight::create(*this, copyop);
        }

        // Changes when the light flickers
        float brightness = 1.f;
        // For the flickering torch of a transparent actor
        float fade = 1.f;
        // Light on surfaces in all directions, the color is only for the ones that face the light
        float ambient = 0.f;
        // 0 if it's the same as the radius
        float attenuationRadius = 0.f;

        // The rest is for post processing shaders. Surfaces are lit from the position of the light, which can be off the
        // lamp model, for example at the hook of a street light. A glow has to be drawn around the lamp itself.
        // From the position of the light to the center of the model
        vsg::dvec3 effectOffset;
        // False for lights without a model, which would get a glow in mid air
        bool visibleSource = false;
        // One offset per flame for chandeliers and candlesticks
        std::vector<vsg::dvec3> effectOffsets;
    };
}

#endif
