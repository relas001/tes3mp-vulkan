#include "precipitation.hpp"

#include <exception>

#include <vsg/state/BindDescriptorSet.h>
#include <vsg/threading/OperationThreads.h>

#include <components/animation/transform.hpp>
#include <components/debug/debuglog.hpp>
#include <components/mwanimation/effect.hpp>
#include <components/pipeline/layout.hpp>
#include <components/pipeline/sets.hpp>
#include <components/settings/settings.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/operation.hpp>

namespace MWRender
{
    namespace
    {
        // The snow around the camera, as in 0.47
        const vsg::vec3 sSnowBox(1024.f, 1024.f, 800.f);
    }

    Precipitation::Precipitation(const MWAnim::Context& ctx, vsg::ref_ptr<vsgUtil::CompileContext> compile,
        const Pipeline::Builder& builder)
        : mContext(ctx)
        , mRain(builder, ctx.textureOptions)
    {
        mContext.compileContext = compile;
        mNode = vsg::Switch::create();
        mNode->addChild(true, mRain.node());

        // The particles of the effect fade through object.alpha in the shader
        mEffectTransform = Anim::Transform::create();
        mEffectRotation = Anim::Transform::create();
        mEffectTransform->children = { mEffectRotation };
        mEffectState = vsg::StateGroup::create();
        mEffectState->stateCommands = { vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS,
            Pipeline::getCompatiblePipelineLayout(), Pipeline::OBJECT_SET,
            vsg::Descriptors{ mEffectObject.descriptor() }) };
        mEffectState->children = { mEffectTransform };
        mNode->addChild(true, mEffectState);
        // Both are compiled later, because the sky is created before the views are known to the compile manager

        mPreloaded = vsg::Group::create();
    }

    Precipitation::~Precipitation()
    {
        if (mEffect)
            mEffect->detach();
    }

    void Precipitation::preload(vsg::OperationThreads& threads, const std::vector<std::string>& effects)
    {
        auto load = [context = mContext, preloaded = mPreloaded, rain = mRain.node(), effects]() {
            context.compileContext->compile(rain);
            for (const std::string& effect : effects)
            {
                try
                {
                    vsg::ref_ptr<vsg::Node> node = context.readNode(effect);
                    if (node && context.compileContext->compile(node))
                        preloaded->addChild(node);
                }
                catch (const std::exception&)
                {
                    // The error is shown when the effect is needed
                }
            }
        };
        threads.add(vsg::ref_ptr{ new vsgUtil::OperationFunc(load) });
    }

    void Precipitation::setRain(const std::string& effect, const RainParameters& params)
    {
        mRain.setParameters(params);
        if (effect == mRainEffect)
            return;
        mRainEffect = effect;
        if (mRainEffect.empty())
        {
            mRain.stop();
            return;
        }
        if (!mRainCompiled)
            mRainCompiled = mContext.compileContext->compile(mRain.node());
        if (mRainCompiled)
            mRain.start();
    }

    void Precipitation::setParticleEffect(const std::string& effect, bool storm)
    {
        mStorm = storm;
        if (effect == mParticleEffectName)
            return;
        mParticleEffectName = effect;
        mBlizzard = effect == Settings::Manager::getString("weatherblizzard", "Models");
        if (mEffect)
        {
            mEffect->detach();
            mEffect.reset();
        }
        if (effect.empty())
            return;

        vsg::ref_ptr<vsg::Node> prototype;
        try
        {
            prototype = mContext.readNode(effect);
        }
        catch (const std::exception& e)
        {
            Log(Debug::Error) << "Error: weather effect " << effect << ": " << e.what();
            return;
        }
        auto [animation, node] = MWAnim::Effect::load(mContext, prototype, std::string(), false);
        mEffect = std::make_unique<MWAnim::Effect>();
        mEffect->mwctx = mContext;
        mEffect->loop = true;
        // As in 0.47, the player moves through the snow, but storms move together with the player
        std::vector<Anim::Transform*> path{ mEffectRotation.get() };
        if (!storm)
        {
            mEffect->particleBox = sSnowBox;
            path.insert(path.begin(), mEffectTransform.get());
        }
        mEffect->compile(animation, node, path, { node.get() });
        mEffect->attachTo(mEffectRotation.get());
        // Also covers the descriptor set with the alpha
        mContext.compileContext->compile(mEffectState);
    }

    void Precipitation::setAlpha(float alpha)
    {
        mRain.setAlpha(alpha);
        mEffectObject.update(mEffectObject.value().alpha, alpha);
    }

    void Precipitation::publish()
    {
        // As in 0.47, there is no precipitation under water
        mNode->setAllChildren(!mUnderwater);
        mRain.publish();
    }

    void Precipitation::update(float dt, const vsg::dvec3& cameraPos, bool underwater)
    {
        mUnderwater = underwater;
        if (underwater)
            return;

        if (mEffect)
        {
            mEffectTransform->translation = vsg::vec3(cameraPos);
            vsg::quat attitude;
            if (mStorm)
            {
                // Morrowind deliberately rotates the blizzard mesh, so so should we.
                attitude = vsg::quat(mBlizzard ? vsg::vec3(-1, 0, 0) : vsg::vec3(0, 1, 0), mStormDirection);
            }
            mEffectRotation->setAttitude(attitude);
            mEffect->run(dt);
        }

        mRain.update(dt, cameraPos);
    }
}
