#ifndef VSGOPENMW_MWRENDER_RAIN_H
#define VSGOPENMW_MWRENDER_RAIN_H

#include <vsg/commands/Draw.h>
#include <vsg/maths/vec3.h>
#include <vsg/maths/vec4.h>
#include <vsg/nodes/Switch.h>

#include <components/animation/transform.hpp>
#include <components/pipeline/descriptorvalue.hpp>
#include <components/vsgutil/composite.hpp>

namespace Pipeline
{
    class Builder;
}
namespace vsg
{
    class Options;
}

namespace MWRender
{
    namespace Data
    {
        using vsg::vec4;
#include <files/shaders/sky/rain/data.glsl>
    }

    struct RainParameters
    {
        float speed = 0.f;
        float entranceSpeed = 1.f;
        float maxRaindrops = 0.f;
        float diameter = 0.f;
        float minHeight = 0.f;
        float maxHeight = 0.f;
        float windSpeed = 0.f;
    };

    // The rain of OpenMW 0.47: the drops stay in a box around the camera, what leaves it on one side comes back in on
    // the other side. It's a single draw call, sky/rain/main.vert calculates where the drops are.
    class Rain : public vsgUtil::Composite<vsg::Switch>
    {
    public:
        Rain(const Pipeline::Builder& builder, vsg::ref_ptr<const vsg::Options> textureOptions);

        // Starts with the first drop
        void start();
        void stop();
        void setParameters(const RainParameters& params) { mParameters = params; }
        void setAlpha(float alpha) { mAlpha = alpha; }
        void update(float dt, const vsg::dvec3& cameraPos);
        // Has to be called while nothing is being recorded
        void publish();

    private:
        RainParameters mParameters;
        float mAlpha = 0.f;
        bool mRunning = false;
        double mTime = 0.0;
        vsg::dvec3 mCameraPos;
        Pipeline::DynamicDescriptorValue<Data::RainData> mData;
        vsg::ref_ptr<Anim::Transform> mTransform;
        vsg::ref_ptr<vsg::Draw> mDraw;
    };
}

#endif
