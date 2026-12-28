#include "light.hpp"

#include <optional>

#include <vsg/core/Array.h>
#include <vsg/core/Value.h>
#include <vsg/maths/transform.h>
#include <vsg/nodes/Transform.h>

#include <components/animation/deltatime.hpp>
#include <components/animation/tmutable.hpp>
#include <components/esm/loadligh.hpp>
#include <components/misc/rng.hpp>
#include <components/view/pointlight.hpp>
#include <components/vsgutil/scenechange.hpp>

#include "color.hpp"

namespace
{
    class LightController : public Anim::TMutable<LightController, View::PointLight>
    {
        Anim::DeltaTime mDt;
        float mBrightness = 0.675f;
        float mTicksToAdvance = 0.f;
        float mPhase;
        float mSpeed;
        int mType;

    public:
        LightController(int type)
            : mType(type)
        {
            hints.autoPlay = true;
            mPhase = 0.25f + Misc::Rng::rollClosedProbability(Misc::Rng::getThreadSeed()) * 0.75f;
            mSpeed = (type & ESM::Light::Flicker || type & ESM::Light::Pulse) ? 0.1f : 0.05f;
        }
        void apply(View::PointLight& light, float time)
        {
            // Updating flickering at 15 FPS like vanilla.
            constexpr float updateRate = 15.f;
            mTicksToAdvance = mDt.get(time) * updateRate * 0.25f + mTicksToAdvance * 0.75f;
            if (mBrightness >= mPhase)
                mBrightness -= mTicksToAdvance * mSpeed;
            else
                mBrightness += mTicksToAdvance * mSpeed;

            if (std::abs(mBrightness - mPhase) < mSpeed)
            {
                if (mType & ESM::Light::Flicker || mType & ESM::Light::FlickerSlow)
                    mPhase = 0.25f + Misc::Rng::rollClosedProbability(Misc::Rng::getThreadSeed()) * 0.75f;
                else // if (mType == LT_Pulse || mType == LT_PulseSlow)
                    mPhase = mPhase <= 0.5f ? 1.f : 0.25f;
            }
            light.brightness = mBrightness * light.fade;
        }
    };

    vsg::ref_ptr<View::PointLight> createLight(const ESM::Light& light)
    {
        auto node = View::PointLight::create();
        node->intensity = light.mData.mRadius;
        node->color = MWAnim::rgbColor(light.mData.mColor);
        if (light.mData.mFlags & ESM::Light::Negative)
            node->color *= -1;
        return node;
    }

    // Finds the transform of a node relative to the root of the model
    class FindFrame : public vsg::Visitor
    {
    public:
        using vsg::Visitor::apply;
        const vsg::Node* target = nullptr;
        bool found = false;
        vsg::dmat4 frame;
        std::vector<vsg::dmat4> stack{ vsg::dmat4() };

        void apply(vsg::Node& node) override
        {
            if (found)
                return;
            if (&node == target)
            {
                frame = stack.back();
                found = true;
                return;
            }
            node.traverse(*this);
        }
        void apply(vsg::Transform& transform) override
        {
            if (found)
                return;
            stack.push_back(transform.transform(stack.back()));
            if (&transform == target)
            {
                frame = stack.back();
                found = true;
            }
            else
                transform.traverse(*this);
            stack.pop_back();
        }
    };

    // Finds the center of the glowing parts, which the NIF loader stores in the model
    class FindGlow : public vsg::Visitor
    {
    public:
        using vsg::Visitor::apply;
        std::optional<vsg::dvec3> center;
        std::vector<vsg::dvec3> centers; // one per flame, only if there is more than one
        std::vector<vsg::dmat4> stack{ vsg::dmat4() };

        bool take(const vsg::Node& node)
        {
            vsg::dvec3 value;
            if (!node.getValue("glowCenter", value))
                return false;
            center = stack.back() * value;
            if (auto array = node.getObject<vsg::dvec3Array>("glowCenters"))
                for (const auto& c : *array)
                    centers.push_back(stack.back() * c);
            return true;
        }
        void apply(vsg::Node& node) override
        {
            if (center || take(node))
                return;
            node.traverse(*this);
        }
        void apply(vsg::Transform& transform) override
        {
            if (center || take(transform))
                return;
            stack.push_back(transform.transform(stack.back()));
            transform.traverse(*this);
            stack.pop_back();
        }
    };

    vsg::ref_ptr<LightController> createLightControllerIfRequired(const ESM::Light& light)
    {
        if (!(light.mData.mFlags
                & (ESM::Light::Flicker | ESM::Light::FlickerSlow | ESM::Light::Pulse | ESM::Light::PulseSlow)))
            return {};
        return LightController::create(light.mData.mFlags);
    }

    // Finds the glowing parts of the model for post processing shaders
    void setEffectCenter(View::PointLight& light, vsg::Node& model, vsg::Group* attachLight)
    {
        light.visibleSource = true;
        FindGlow glow;
        model.accept(glow);
        if (!glow.center)
            return;
        const vsg::dvec3 center = *glow.center;
        vsg::dmat4 frame;
        if (attachLight)
        {
            FindFrame find;
            find.target = attachLight;
            model.accept(find);
            if (!find.found)
                return;
            frame = find.frame;
        }
        light.effectOffset = vsg::inverse(frame) * center - light.position;
        if (glow.centers.size() > 1)
        {
            const vsg::dmat4 toLight = vsg::inverse(frame);
            for (const auto& c : glow.centers)
                light.effectOffsets.push_back(toLight * c - light.position);
        }
    }
}

namespace MWAnim
{
    View::PointLight* addLight(vsg::Group* attachLight, vsg::Group* fallback, vsg::Node* model, const ESM::Light& light,
        Anim::Controllers& controllers)
    {
        vsgUtil::beforeSceneChange("light");
        auto l = createLight(light);
        if (!attachLight && model)
            model->getValue("lightPosition", l->position);
        if (model)
            setEffectCenter(*l, *model, attachLight);
        (attachLight ? attachLight : fallback)->addChild(l);
        if (auto ctrl = createLightControllerIfRequired(light))
        {
            ctrl->attachTo(*l);
            controllers.emplace_back(ctrl, l);
        }
        return l;
    }
}
