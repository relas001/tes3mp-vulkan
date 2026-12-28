#ifndef VSGOPENMW_MWRENDER_PRECIPITATION_H
#define VSGOPENMW_MWRENDER_PRECIPITATION_H

#include <memory>
#include <string>
#include <vector>

#include <vsg/maths/vec3.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/Switch.h>

#include <components/mwanimation/context.hpp>
#include <components/pipeline/object.hpp>

#include "rain.hpp"

namespace Anim
{
    class Transform;
}
namespace MWAnim
{
    struct Effect;
}
namespace vsg
{
    class OperationThreads;
}
namespace vsgUtil
{
    class CompileContext;
}

namespace MWRender
{
    // Rain, snow and storms, as in OpenMW 0.47. Snow and storms are particle effects around the camera.
    class Precipitation
    {
    public:
        Precipitation(const MWAnim::Context& ctx, vsg::ref_ptr<vsgUtil::CompileContext> compile,
            const Pipeline::Builder& builder);
        ~Precipitation();

        vsg::ref_ptr<vsg::Node> node() const { return mNode; }

        // Loads the effects in another thread, so the game doesn't have to wait when the weather changes
        void preload(vsg::OperationThreads& threads, const std::vector<std::string>& effects);

        void setRain(const std::string& effect, const RainParameters& params);
        void setParticleEffect(const std::string& effect, bool storm);
        void setAlpha(float alpha);
        void setStormDirection(const vsg::vec3& direction) { mStormDirection = direction; }
        void update(float dt, const vsg::dvec3& cameraPos, bool underwater);
        // Has to be called while nothing is being recorded
        void publish();

        bool hasRain() const { return !mRainEffect.empty(); }
        bool hasParticleEffect() const { return !mParticleEffectName.empty(); }

    private:
        MWAnim::Context mContext;
        vsg::ref_ptr<vsg::Switch> mNode;
        bool mUnderwater = false;

        std::string mRainEffect;
        Rain mRain;
        bool mRainCompiled = false;

        vsg::ref_ptr<vsg::Group> mPreloaded;

        std::string mParticleEffectName;
        bool mBlizzard = false;
        bool mStorm = false;
        vsg::vec3 mStormDirection{ 0.f, 1.f, 0.f };
        Pipeline::Object mEffectObject;
        vsg::ref_ptr<vsg::StateGroup> mEffectState;
        vsg::ref_ptr<Anim::Transform> mEffectTransform; // follows the camera
        vsg::ref_ptr<Anim::Transform> mEffectRotation;
        std::unique_ptr<MWAnim::Effect> mEffect;
    };
}

#endif
