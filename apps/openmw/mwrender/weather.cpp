#include "weather.hpp"

#include <vsg/commands/BeginQuery.h>
#include <vsg/commands/Draw.h>
#include <vsg/commands/EndQuery.h>
#include <vsg/commands/ResetQueryPool.h>
#include <vsg/io/Options.h>
#include <vsg/nodes/DepthSorted.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/StateSwitch.h>
#include <vsg/utils/SharedObjects.h>

#include <components/animation/clone.hpp>
#include <components/animation/transform.hpp>
#include <components/fallback/fallback.hpp>
#include <components/misc/resourcehelpers.hpp>
#include <components/misc/rng.hpp>
#include <components/pipeline/builder.hpp>
#include <components/pipeline/graphics.hpp>
#include <components/pipeline/material.hpp>
#include <components/pipeline/override.hpp>
#include <components/pipeline/sets.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>
#include <components/vsgadapters/osgcompat.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/readimage.hpp>
#include <components/vsgutil/readnode.hpp>
#include <components/vsgutil/readshader.hpp>
#include <components/vsgutil/scenechange.hpp>
#include <components/vsgutil/searchbytype.hpp>
#include <components/vsgutil/setbin.hpp>
#include <components/vsgutil/share.hpp>
#include <components/vsgutil/viewrelative.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include "../mwworld/weather.hpp"

#include "bin.hpp"
#include "mask.hpp"
#include "precipitation.hpp"
#include "weatherdata.hpp"

namespace
{
    void depthOff(Pipeline::Options& o)
    {
        o.depthTest = false;
        o.depthWrite = false;
    }

    // Only where nothing else was drawn, see sky/depth.glsl
    void behindEverything(Pipeline::Options& o)
    {
        o.depthTest = true;
        o.depthWrite = false;
    }

    template <class T>
    void share(vsg::ref_ptr<T>& obj, vsg::ref_ptr<const vsg::Options> options)
    {
        vsgUtil::share_if(options->sharedObjects, obj);
    }

    static const auto sDrawQuad = vsg::Draw::create(4, 1, 0, 0);
}

namespace MWRender
{
    struct Atmosphere
    {
        static void pipelineOptions(Pipeline::Options& o)
        {
            o.shader.path = "sky/atmosphere";
            behindEverything(o);
        }
    };

    class AtmosphereNight : public Anim::Transform // vsgUtil::Composite<Anim::Transform> // ToggleComposite
    {
    public:
        Pipeline::Material material;
        static void pipelineOptions(Pipeline::Options& o)
        {
            o.shader.path = "sky/night";
            behindEverything(o);
            o.blend = true;
        }
    };

    class Clouds : public Anim::Transform
    {
        vsg::ref_ptr<vsg::StateSwitch> mStateSwitch;
        vsg::ref_ptr<const vsg::BindDescriptorSet> mReplaceBds;
        std::map<vsg::ref_ptr<vsg::Descriptor>, vsg::ref_ptr<vsg::BindDescriptorSet>> mTextureMap;

    public:
        Pipeline::Material material;
        Pipeline::DynamicDescriptorValue<vsg::mat4> texmat{ Pipeline::Descriptors::TEXMAT_BINDING };
        Clouds(vsg::ref_ptr<vsg::Node> node)
        {
            mStateSwitch = vsg::StateSwitch::create();

            auto replaceBds = [this](const vsg::Node& n) -> vsg::ref_ptr<vsg::Node> {
                if (auto* bds = dynamic_cast<const vsg::BindDescriptorSet*>(&n))
                {
                    if (bds->pipelineBindPoint != VK_PIPELINE_BIND_POINT_GRAPHICS)
                        return {};
                    mReplaceBds = bds;
                    mStateSwitch->slot = bds->slot;
                    return mStateSwitch;
                }
                return {};
            };
            Anim::cloneIfRequired(node, replaceBds);
            addChild(node);
        }
        static void pipelineOptions(Pipeline::Options& o)
        {
            behindEverything(o);
            o.blend = true;
            o.shader.path = "sky/clouds";
            o.shader.addMode(Pipeline::Mode::DIFFUSE_MAP);
            o.shader.addMode(Pipeline::Mode::TEXMAT);
            o.shader.addMode(Pipeline::Mode::MATERIAL);
        }
        bool textureValid() const { return !mStateSwitch->children.empty(); }
        void setTexture(vsg::ref_ptr<vsg::Descriptor> texture, vsgUtil::CompileContext& compile)
        {
            if (!mReplaceBds)
                return;
            auto found = mTextureMap.find(texture);
            if (found == mTextureMap.end())
            {
                auto bds = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, mReplaceBds->layout,
                    mReplaceBds->firstSet, vsg::Descriptors{ texture, material.descriptor(), texmat.descriptor() });
                if (compile.compile(bds))
                    found = mTextureMap.emplace(texture, bds).first;
            }
            // This is called every frame, but the texture rarely changes. The previous frame may still be recorded,
            // so only change the children when needed.
            if (found != mTextureMap.end()
                && (mStateSwitch->children.size() != 1 || mStateSwitch->children[0].stateCommand != found->second
                    || mStateSwitch->children[0].mask != vsg::MASK_ALL))
            {
                vsgUtil::beforeSceneChange("cloud texture");
                mStateSwitch->children = {{ vsg::MASK_ALL, found->second }};
            }
        }
    };

    class CelestialBody : public Anim::Transform
    {
    public:
        Pipeline::Material material;
        CelestialBody(float scaleFactor = 1.f) { scale = vsg::vec3(450, 450, 450) * scaleFactor; }
        Pipeline::Options pipelineOptions(const std::string& shader)
        {
            auto options = Pipeline::Options{ .shader = { shader, Pipeline::modes({ Pipeline::Mode::MATERIAL, Pipeline::Mode::DIFFUSE_MAP }) },
                .primitiveTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                .blend = true,
                .cullMode = VK_CULL_MODE_NONE };
            behindEverything(options);
            return options;
        }

        void setDirection(vsg::vec3 dir)
        {
            dir = vsg::normalize(dir);
            const float distance = 1000.0f;
            translation = dir * distance;
            setAttitude(vsg::quat(vsg::vec3(0.0f, 0.0f, 1.0f), dir));
        }
    };

    class SunGlare : public vsgUtil::Composite<vsg::StateGroup>
    {
        float mFaderMax;
    public:
        Pipeline::Material material;
        SunGlare(const Pipeline::Builder& builder)
        {
            mNode = vsg::StateGroup::create();
            auto color = toVsg(Fallback::Map::getColour("Weather_Sun_Glare_Fader_Color"));
            // Replicating a design flaw in MW. The color was being set on both ambient and emissive properties, which
            // multiplies the result by two, then finally gets clamped by the fixed function pipeline. With the default
            // INI settings, only the red component gets clamped, so the resulting color looks more orange than red.
            color *= 2;
            for (int i = 0; i < 3; ++i)
                color[i] = std::min(1.f, color[i]);
            mFaderMax = Fallback::Map::getFloat("Weather_Sun_Glare_Fader_Max");
            auto faderAngleMax = Fallback::Map::getFloat("Weather_Sun_Glare_Fader_Angle_Max");
            color.a = vsg::radians(faderAngleMax); // the shader takes the angle from there
            material.value().emissive = color;

            auto pipelineOptions
                = Pipeline::Options{ .shader = { "sky/sunglare", Pipeline::modes({ Pipeline::Mode::MATERIAL }) },
                    .blend = true, .dstBlendFactor = VK_BLEND_FACTOR_ONE, .cullMode = VK_CULL_MODE_NONE };
            depthOff(pipelineOptions);

            auto pipeline = builder.graphics->getOrCreate(pipelineOptions);
            auto bds = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline->layout,
                Pipeline::TEXTURE_SET, vsg::Descriptors{ material.descriptor() });
            mNode->stateCommands = { pipeline, bds };
            mNode->children = { sDrawQuad };
        }
        void update(float alpha) { material.setAlpha(mFaderMax * alpha); }
    };

    class Sun : public CelestialBody
    {
        Pipeline::Material sunFlashMaterial;
        vsg::ref_ptr<vsg::QueryPool> mQueryPool;
        const uint32_t mQueryCount = 2;
        vsg::ref_ptr<Anim::Transform> mFlash;
        vsg::ref_ptr<vsg::Switch> mSwitch;
        std::unique_ptr<SunGlare> mGlare;
        vsg::ref_ptr<vsg::Node> mResetQueryPool;
        // Frames until the GPU has reset the query pool for the first time
        const uint32_t mQueryDelay = 4;
        uint32_t mQueryFrames = 0;
        float mQueryRatio = 0.f;
        // Changes in a tenth of a second and not at once
        float mVisibleRatio = 0.f;

    public:
        float glareView = 1.f;
        float glareTimeOfDayFade = 1.f;
        bool enabled = true;
        bool sunglare = true;
        Sun(vsg::ref_ptr<const vsg::Options> textureOptions, const Pipeline::Builder& builder, bool occlusionQueryPrecise)
        {
            VkQueryControlFlags queryControlFlags{};
            if (occlusionQueryPrecise)
                queryControlFlags |= VK_QUERY_CONTROL_PRECISE_BIT;
            {
                mQueryPool = vsg::QueryPool::create();
                mQueryPool->queryType = VK_QUERY_TYPE_OCCLUSION;
                mQueryPool->queryCount = mQueryCount;
                mResetQueryPool = vsg::ResetQueryPool::create(mQueryPool);
            }

            auto sampler = builder.createSampler();
            sampler->addressModeU = sampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            share(sampler, textureOptions);

            auto sunTex = vsg::DescriptorImage::create(sampler, vsgUtil::readImage("tx_sun_05.dds", textureOptions));

            auto pipeline = builder.graphics->getOrCreate(pipelineOptions("sky/sun"));
            auto sunBds = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline->layout,
                Pipeline::TEXTURE_SET, vsg::Descriptors{ sunTex, material.descriptor() });
            {
                auto sg = vsg::StateGroup::create();
                sg->stateCommands = { pipeline, sunBds };
                sg->children = { sDrawQuad };
                addChild(sg);
            }

            // The first query counts all pixels of the sun, the second one those that aren't covered by the world
            auto binGroup = vsg::Group::create();
            for (uint32_t i = 0; i < mQueryCount; ++i)
            {
                binGroup->addChild(vsg::BeginQuery::create(mQueryPool, i, queryControlFlags));
                auto queryPipeline = builder.graphics->getOrCreate(queryOptions(i == 1));
                auto sg = vsg::StateGroup::create();
                sg->stateCommands = { queryPipeline, sunBds };
                sg->children = { sDrawQuad };
                binGroup->addChild(sg);
                binGroup->addChild(vsg::EndQuery::create(mQueryPool, i));
            }

            mSwitch = vsg::Switch::create();
            {
                auto sg = vsg::StateGroup::create();
                auto options = pipelineOptions("sky/sun");
                depthOff(options);
                auto flashPipeline = builder.graphics->getOrCreate(options);
                auto flashTex = vsgUtil::readImage("tx_sun_flash_grey_05.dds", textureOptions);
                auto sampler = builder.createSampler();
                sampler->addressModeU = sampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                share(sampler, textureOptions);
                auto descriptorImage = vsg::DescriptorImage::create(sampler, flashTex);

                sunFlashMaterial.value().emissive = vsg::vec4(1, 1, 1, 1 );
                auto bds = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, flashPipeline->pipeline->layout,
                    Pipeline::TEXTURE_SET, vsg::Descriptors{ descriptorImage, sunFlashMaterial.descriptor() });
                sg->stateCommands = { flashPipeline, bds };
                mFlash = vsg::ref_ptr{ new Anim::Transform };
                mFlash->children = { sDrawQuad };
                sg->children = { mFlash };
                mSwitch->addChild(false, sg);
            }
            mGlare = std::make_unique<SunGlare>(builder);
            mSwitch->addChild(false, mGlare->node());
            // The query comes before the first person hands, because they must not cover the sun. The glare comes
            // after them and is drawn on top. That's why these are two bins.
            addChild(vsgUtil::createBinSetter(Bin_SunQuery, binGroup));
            addChild(vsgUtil::createBinSetter(Bin_SunGlare, mSwitch));
        }
        Pipeline::Options queryOptions(bool depthTest)
        {
            auto options = pipelineOptions("sky/sunquery");
            options.colorWrite = false;
            options.depthTest = depthTest;
            return options;
        }
        vsg::ref_ptr<vsg::Node> resetNode() { return mResetQueryPool; }
        void setColor(const vsg::vec4& color) { material.update(material.value().emissive, color); }
        void updateQuery()
        {
            std::vector<uint64_t> results(mQueryCount);
            if (mQueryPool->getResults(results, 0, 0) != VK_SUCCESS)
                return;
            auto total = results[0];
            auto visible = results[1];
            mQueryRatio = total > 0 ? static_cast<float>(visible) / total : 0.f;
        }
        void updateFlash()
        {
            const float fadeThreshold = 0.1f;
            const bool fade = mVisibleRatio < fadeThreshold;
            const float alpha = material.value().diffuse.a;
            sunFlashMaterial.update(
                sunFlashMaterial.value().emissive, fade ? vsg::vec4(1, 1, 1, 1) : material.value().emissive);
            sunFlashMaterial.setAlpha(fade ? alpha * mVisibleRatio / fadeThreshold : alpha);
            const float threshold = 0.6f;
            mFlash->setScale(2.6f * (mVisibleRatio * (1.f - threshold) + threshold));
        }
        void update(float duration)
        {
            if (!enabled)
            {
                mQueryFrames = 0;
                return;
            }
            if (mQueryFrames < mQueryDelay)
                ++mQueryFrames;
            else
                updateQuery();

            const float change = duration * 10.f;
            mVisibleRatio = std::clamp(mQueryRatio, mVisibleRatio - change, mVisibleRatio + change);

            const float glare = sunglare ? glareView * material.value().diffuse.a * mVisibleRatio : 0.f;
            mSwitch->setAllChildren(glare > 0.f);

            mGlare->update(glare * glareTimeOfDayFade);
            if (mVisibleRatio > 0.f)
                updateFlash();
        }
    };

    class Moon : public CelestialBody
    {
    public:
        enum class Type
        {
            Masser = 0,
            Secunda
        };

        Moon(vsg::ref_ptr<const vsg::Options> options, float scaleFactor, Type type, const Pipeline::Builder& builder)
            : CelestialBody(scaleFactor)
            , mType(type)
        {
            // The default colour is black
            material.value().emissive = vsg::vec4(1, 1, 1, 1);
            auto circleImage = vsgUtil::readImage(
                std::string("tx_mooncircle_full_") + (type == Type::Masser ? "m" : "s") + ".dds", options);
            auto sampler = builder.createSampler();
            sampler->addressModeU = sampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            share(sampler, options);

            mCircleTex = vsg::DescriptorImage::create(sampler, circleImage);

            auto po = pipelineOptions("sky/moon");
            po.shader.addMode(Pipeline::Mode::GLOW_MAP);
            auto sg = vsg::StateGroup::create();
            mPipeline = builder.graphics->getOrCreate(po);
            mStateSwitch = vsg::StateSwitch::create();
            for (uint32_t i = 0; i < static_cast<uint32_t>(MoonState::Phase::Count); ++i)
            {
                auto bds = createBindDescriptorSet(options, static_cast<MoonState::Phase>(i), builder);
                mStateSwitch->add(vsg::boolToMask(i == 0), bds);
                mStateSwitch->slot = bds->slot;
            }
            sg->stateCommands = { mPipeline, mStateSwitch };
            sg->children = { sDrawQuad };
            children = { sg };
        }
        std::string phaseName(MoonState::Phase phase)
        {
            switch (phase)
            {
                case MoonState::Phase::New:
                    return "new";
                case MoonState::Phase::WaxingCrescent:
                    return "one_wax";
                case MoonState::Phase::FirstQuarter:
                    return "half_wax";
                case MoonState::Phase::WaxingGibbous:
                    return "three_wax";
                case MoonState::Phase::WaningCrescent:
                    return "one_wan";
                case MoonState::Phase::ThirdQuarter:
                    return "half_wan";
                case MoonState::Phase::WaningGibbous:
                    return "three_wan";
                case MoonState::Phase::Full:
                    return "full";
                default:
                    return {};
            }
        }
        vsg::ref_ptr<vsg::BindDescriptorSet> createBindDescriptorSet(
            vsg::ref_ptr<const vsg::Options> options, MoonState::Phase phase, const Pipeline::Builder& builder)
        {
            std::string textureName = "tx_";
            if (mType == Moon::Type::Secunda)
                textureName += "secunda_";
            else
                textureName += "masser_";
            textureName += phaseName(phase) + ".dds";

            auto sampler = builder.createSampler();
            sampler->addressModeU = sampler->addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            share(sampler, options);
            auto descriptorImage = vsg::DescriptorImage::create(
                sampler, vsgUtil::readImage(textureName, options), Pipeline::Descriptors::GLOW_UNIT);

            auto descriptors = vsg::Descriptors{ descriptorImage, mCircleTex, material.descriptor() };
            return vsg::BindDescriptorSet::create(
                VK_PIPELINE_BIND_POINT_GRAPHICS, mPipeline->pipeline->layout, Pipeline::TEXTURE_SET, descriptors);
        }
        void setColor(const vsg::vec4& color)
        {
            auto& emissive = material.value().emissive;
            material.update(emissive, vsg::vec4(color.x, color.y, color.z, emissive.a));
        }
        void setState(const MoonState state)
        {
            float radsX = ((state.mRotationFromHorizon) * static_cast<float>(osg::PI)) / 180.0f;
            float radsZ = ((state.mRotationFromNorth) * static_cast<float>(osg::PI)) / 180.0f;

            vsg::quat rotX(radsX, vsg::vec3(1.0f, 0.0f, 0.0f));
            vsg::quat rotZ(radsZ, vsg::vec3(0.0f, 0.0f, 1.0f));

            auto direction = rotX * rotZ * vsg::vec3(0.0f, 1.0f, 0.0f);
            setDirection(direction);

            // The moon quad is initially oriented facing down, so we need to offset its X-axis
            // rotation to rotate it to face the camera when sitting at the horizon.
            vsg::quat attX((-static_cast<float>(vsg::PI) / 2.0f) + radsX, vsg::vec3(1.0f, 0.0f, 0.0f));
            setAttitude(attX * rotZ);

            setPhase(state.mPhase);

            material.update(material.value().emissive.a, state.mShadowBlend);
            material.setAlpha(state.mMoonAlpha);
        }
        unsigned int getPhaseInt() const
        {
            switch (mPhase)
            {
                case MoonState::Phase::New:
                    return 0;
                case MoonState::Phase::WaxingCrescent:
                    return 1;
                case MoonState::Phase::WaningCrescent:
                    return 1;
                case MoonState::Phase::FirstQuarter:
                    return 2;
                case MoonState::Phase::ThirdQuarter:
                    return 2;
                case MoonState::Phase::WaxingGibbous:
                    return 3;
                case MoonState::Phase::WaningGibbous:
                    return 3;
                case MoonState::Phase::Full:
                    return 4;
                default:
                    return 0;
            }
        }
        void setPhase(const MoonState::Phase& phase)
        {
            for (uint32_t i = 0; i < static_cast<uint32_t>(MoonState::Phase::Count); ++i)
                mStateSwitch->children[i].mask = vsg::boolToMask(static_cast<MoonState::Phase>(i) == phase);
        }

    private:
        vsg::ref_ptr<vsg::DescriptorImage> mCircleTex;
        vsg::ref_ptr<vsg::StateSwitch> mStateSwitch;
        vsg::ref_ptr<vsg::BindGraphicsPipeline> mPipeline;
        Type mType;
        MoonState::Phase mPhase;
    };

    Sky::Sky(Resource::ResourceSystem& resourceSystem, vsg::ref_ptr<vsgUtil::CompileContext> compile, bool occlusionQueryPrecise)
        : mCompile(compile)
        , mTextureOptions(resourceSystem.textureOptions)
        , mStormParticleDirection(MWWorld::Weather::defaultDirection())
        , mStormDirection(MWWorld::Weather::defaultDirection())
    {
        mNode = new vsgUtil::ViewRelative;
        auto nodeOptions = vsg::Options::create(*resourceSystem.nodeOptions);
        auto override_ = vsg::ref_ptr{ new Pipeline::Override };
        override_->attachTo(*nodeOptions);
        mAtmosphere = std::make_unique<Atmosphere>();
        {
            override_->pipelineOptions = Atmosphere::pipelineOptions;
            mNode->addChild(vsgUtil::readNode(Settings::Manager::getString("skyatmosphere", "Models"), nodeOptions));
        }
        override_->material = {};
        mSwitch = vsg::Switch::create();
        mNode->addChild(mSwitch);
        {
            override_->pipelineOptions = AtmosphereNight::pipelineOptions;
            auto t = vsg::ref_ptr{ new AtmosphereNight };
            override_->material = t->material.descriptor();
            vsg::ref_ptr<vsg::Node> node;
            auto night02 = Settings::Manager::getString("skynight02", "Models");
            if (resourceSystem.getVFS()->exists("meshes/" + night02))
                node = vsgUtil::readNode(night02, nodeOptions);
            else
                node = vsgUtil::readNode(Settings::Manager::getString("skynight01", "Models"), nodeOptions);
            t->children = { node };
            mAtmosphereNight.setup(t, mSwitch, false);
            override_->material = {};
        }
        // The water passes don't draw the sun
        mSun.enabledMask = Mask_Sun;
        mSun.setup(vsg::ref_ptr{ new Sun(resourceSystem.textureOptions, *resourceSystem.builder, occlusionQueryPrecise) }, mSwitch, true);

        mMasser.setup(
            vsg::ref_ptr{ new Moon(resourceSystem.textureOptions, Fallback::Map::getFloat("Moons_Masser_Size") / 125,
                Moon::Type::Masser, *resourceSystem.builder) },
            mSwitch, true);
        mSecunda.setup(
            vsg::ref_ptr{ new Moon(resourceSystem.textureOptions, Fallback::Map::getFloat("Moons_Secunda_Size") / 125,
                Moon::Type::Secunda, *resourceSystem.builder) },
            mSwitch, true);
        mMoonScriptColor = toVsg(Fallback::Map::getColour("Moons_Script_Color"));

        {
            override_->pipelineOptions = Clouds::pipelineOptions;
            auto node = vsgUtil::readNode(Settings::Manager::getString("skyclouds", "Models"), nodeOptions);
            mClouds.setup(vsg::ref_ptr{ new Clouds(node) }, mSwitch, false);
            mNextClouds.setup(vsg::ref_ptr{ new Clouds(node) }, mSwitch, false);
        }
    }

    Sky::~Sky() {}

    vsg::ref_ptr<vsg::Node> Sky::resetNode()
    {
        return mSun->resetNode();
    }

    int Sky::getMasserPhase() const
    {
        return mMasser->getPhaseInt();
    }

    int Sky::getSecundaPhase() const
    {
        return mSecunda->getPhaseInt();
    }

    bool Sky::hasRain() const
    {
        return mPrecipitation && mPrecipitation->hasRain();
    }

    float Sky::getRainIntensity() const
    {
        if (!mIsStorm && (hasRain() || (mPrecipitation && mPrecipitation->hasParticleEffect())))
            return mPrecipitationAlpha;
        return 0.f;
    }

    void Sky::update(float duration)
    {
        // UV Scroll the clouds
        mCloudAnimationTimer += duration * mCloudSpeed * 0.003;
        vsg::mat4 texmat = vsg::translate(vsg::vec3(0, -mCloudAnimationTimer, 0));
        mClouds->texmat.value() = texmat;
        mClouds->texmat.dirty();
        if (mCloudBlendFactor > 0)
        {
            mNextClouds->texmat.value() = texmat;
            mNextClouds->texmat.dirty();
        }

        // morrowind rotates each cloud mesh independently
        osg::Quat rotation;
        rotation.makeRotate(MWWorld::Weather::defaultDirection(), mStormDirection);
        mClouds->setAttitude(toVsg(rotation));

        rotation.makeRotate(MWWorld::Weather::defaultDirection(), mNextStormDirection);
        mNextClouds->setAttitude(toVsg(rotation));

        // As in 0.47, the stars make a full turn in four days
        mAtmosphereNightRoll += MWBase::Environment::get().getWorld()->getTimeScaleFactor() * duration
            * vsg::radians(360.f) / (3600.f * 96.f);
        setAtmosphereNightRoll(mAtmosphereNightRoll);

        if (mPrecipitation)
        {
            mPrecipitation->setStormDirection(toVsg(mStormParticleDirection));
            mPrecipitation->update(duration, mCameraPosition, mUnderwater);
        }

        mSun->update(duration);
    }

    void Sky::setAtmosphereNightRoll(float roll)
    {
        mAtmosphereNight->setAttitude(vsg::quat(roll, vsg::vec3(0, 0, 1)));
    }

    void Sky::setMoonColour(bool red)
    {
        mSecunda->setColor(red ? mMoonScriptColor : vsg::vec4(1, 1, 1, 1));
    }

    void Sky::setWeather(const WeatherResult& weather)
    {
        mBaseWindSpeed = weather.mBaseWindSpeed;

        if (mPrecipitation)
        {
            mPrecipitation->setRain(weather.mRainEffect,
                { weather.mRainSpeed, weather.mRainEntranceSpeed, static_cast<float>(weather.mRainMaxRaindrops),
                    weather.mRainDiameter, weather.mRainMinHeight, weather.mRainMaxHeight, weather.mWindSpeed });
            mPrecipitation->setParticleEffect(weather.mParticleEffect, weather.mIsStorm);
            mPrecipitation->setAlpha(weather.mPrecipitationAlpha);
        }

        mIsStorm = weather.mIsStorm;
        mStormDirection = weather.mStormDirection;
        mNextStormDirection = weather.mNextStormDirection;

        mClouds->setTexture(getOrCreateCloudTexture(weather.mCloudTexture), *mCompile);
        mClouds.setEnabled(mClouds->textureValid());
        mCloudBlendFactor = std::clamp(weather.mCloudBlendFactor, 0.f, 1.f);
        mClouds->material.setAlpha(1.f - mCloudBlendFactor);
        if (!weather.mNextCloudTexture.empty())
        {
            mNextClouds->setTexture(getOrCreateCloudTexture(weather.mNextCloudTexture), *mCompile);
            mNextClouds->material.setAlpha(mCloudBlendFactor);
        }
        mNextClouds.setEnabled(mCloudBlendFactor > 0.f && mNextClouds->textureValid());
        // Slightly brighter than the fog
        vsg::vec4 cloudColor = toVsg(weather.mFogColor);
        for (int i = 0; i < 3; ++i)
            cloudColor[i] = std::min(cloudColor[i] + 0.13f, 1.f);
        mClouds->material.update(mClouds->material.value().emissive, cloudColor);
        mNextClouds->material.update(mNextClouds->material.value().emissive, cloudColor);
        mCloudSpeed = weather.mCloudSpeed;

        mSkyColor = toVsg(weather.mSkyColor);
        mSkyColor.a = weather.mGlareView;

        mSun->setColor(toVsg(weather.mSunDiscColor));
        mSun->material.setAlpha(weather.mSunDiscColor.a());
        mSun->glareView = weather.mGlareView;

        if (weather.mNight)
            mAtmosphereNight->material.setAlpha(weather.mNightFade);
        mAtmosphereNight.setEnabled(weather.mNight);

        mPrecipitationAlpha = weather.mPrecipitationAlpha;
        mLightSize = 8 + (weather.mNightFade * 20);
    }

    void Sky::sunEnable()
    {
        mSun.setEnabled(true);
        mSun->enabled = true;
    }

    void Sky::sunDisable()
    {
        mSun.setEnabled(false);
        mSun->enabled = false;
    }

    float Sky::getSunDisc()
    {
        // A bit more than the disc in the texture of the game
        return mSun->enabled ? std::cos(vsg::radians(4.5f)) : 2.f;
    }

    void Sky::setStormParticleDirection(const osg::Vec3f& direction)
    {
        mStormParticleDirection = direction;
    }

    void Sky::setSunDirection(const osg::Vec3f& direction)
    {
        mSun->setDirection(toVsg(direction));
    }

    void Sky::setMasserState(const MoonState& state)
    {
        mMasser->setState(state);
    }

    void Sky::setSecundaState(const MoonState& state)
    {
        mSecunda->setState(state);
    }

    void Sky::setDate(int day, int month)
    {
        mDay = day;
        mMonth = month;
    }

    void Sky::setGlareTimeOfDayFade(float val)
    {
        mSun->glareTimeOfDayFade = val;
    }

    void Sky::setSunglare(bool enabled)
    {
        mSun->sunglare = enabled;
    }

    void Sky::createPrecipitation(const MWAnim::Context& ctx, const Pipeline::Builder& builder)
    {
        mPrecipitation = std::make_unique<Precipitation>(ctx, mCompile, builder);
    }

    void Sky::preload(vsg::OperationThreads& threads, const std::vector<std::string>& effects)
    {
        if (mPrecipitation)
            mPrecipitation->preload(threads, effects);
    }

    vsg::ref_ptr<vsg::Node> Sky::precipitationNode() const
    {
        return mPrecipitation ? mPrecipitation->node() : vsg::ref_ptr<vsg::Node>();
    }

    void Sky::publish()
    {
        if (mPrecipitation)
            mPrecipitation->publish();
    }

    void Sky::setCamera(const vsg::dvec3& position, bool underwater)
    {
        mCameraPosition = position;
        mUnderwater = underwater;
    }

    vsg::ref_ptr<vsg::Descriptor> Sky::getOrCreateCloudTexture(const std::string& file)
    {
        auto found = mCloudTextures.find(file);
        if (found == mCloudTextures.end())
        {
            auto data = vsgUtil::readImage(file, mTextureOptions);
            auto sampler = vsg::Sampler::create();
            share(sampler, mTextureOptions);
            auto descriptor = vsg::DescriptorImage::create(sampler, data);
            found = mCloudTextures.emplace(file, descriptor).first;
        }
        return found->second;
    }
}
