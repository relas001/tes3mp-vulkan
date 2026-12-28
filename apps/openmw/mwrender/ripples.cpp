#include "ripples.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>

#include <osg/Math>

#include <vsg/commands/Draw.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/nodes/Switch.h>
#include <vsg/state/BindDescriptorSet.h>
#include <vsg/state/DescriptorBuffer.h>
#include <vsg/state/DescriptorImage.h>
#include <vsg/state/StateSwitch.h>
#include <vsg/utils/SharedObjects.h>

#include <components/fallback/fallback.hpp>
#include <components/misc/rng.hpp>
#include <components/pipeline/bindings.hpp>
#include <components/pipeline/builder.hpp>
#include <components/pipeline/graphics.hpp>
#include <components/pipeline/sets.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/vsgutil/readimage.hpp>
#include <components/vsgutil/share.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include "../mwmechanics/actorutil.hpp"

namespace MWRender
{
    namespace
    {
        constexpr size_t sMaxRipples = 500;
        // All textures are shown within this time in seconds, as in 0.47
        constexpr float sAnimationLength = 0.3f;
    }

    Ripples::Ripples(Resource::ResourceSystem* resourceSystem)
        : mLifetime(std::max(0.1f, Fallback::Map::getFloat("Water_RippleLifetime")))
    {
        auto root = vsg::Switch::create();
        mNode = root;

        Pipeline::Options pipelineOptions{ .shader = { "water/ripples", { Pipeline::modes({ Pipeline::Mode::DIFFUSE_MAP }) } },
            .primitiveTopology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
            .depthWrite = false,
            .blend = true,
            .depthBias = true,
            .cullMode = VK_CULL_MODE_NONE };
        auto pipeline = resourceSystem->builder->graphics->getOrCreate(pipelineOptions);

        mData = vsg::vec4Array::create(sMaxRipples + 1, vsg::vec4(0.f, 0.f, 0.f, -mLifetime));
        mData->set(0, vsg::vec4(mLifetime, Fallback::Map::getFloat("Water_RippleRotSpeed"), 0.f, 0.f));
        mData->properties.dataVariance = vsg::DataVariance::DYNAMIC_DATA;
        auto buffer = vsg::DescriptorBuffer::create(
            mData, Pipeline::Descriptors::PARTICLE_BINDING, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

        auto sampler = resourceSystem->builder->createSampler();
        vsgUtil::share_if(resourceSystem->textureOptions->sharedObjects, sampler);
        mFrames = vsg::StateSwitch::create();
        const int frameCount = std::clamp(Fallback::Map::getInt("Water_RippleFrameCount"), 0, 320);
        const std::string& texture = Fallback::Map::getString("Water_RippleTexture");
        for (int i = 0; i < frameCount; ++i)
        {
            std::ostringstream texname;
            texname << "textures/water/" << texture << std::setw(2) << std::setfill('0') << i << ".dds";
            auto image = vsgUtil::readImage(texname.str(), resourceSystem->textureOptions);
            if (!image)
                continue;
            auto bds = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline->layout,
                Pipeline::TEXTURE_SET,
                vsg::Descriptors{ vsg::DescriptorImage::create(sampler, image, Pipeline::Descriptors::DIFFUSE_UNIT),
                    buffer });
            mFrames->slot = bds->slot;
            mFrames->children.push_back({ mFrames->children.empty() ? vsg::MASK_ALL : vsg::MASK_OFF, bds });
        }
        if (mFrames->children.empty())
            return;

        mRipples.reserve(sMaxRipples);
        mDraw = vsg::Draw::create(4, 0, 0, 0);
        auto stateGroup = vsg::StateGroup::create();
        stateGroup->stateCommands = { pipeline, mFrames };
        stateGroup->children = { mDraw };
        root->addChild(false, stateGroup);
    }

    void Ripples::addEmitter(const MWWorld::ConstPtr& ptr)
    {
        mEmitters.push_back({ ptr, osg::Vec3f() });
    }

    void Ripples::removeEmitter(const MWWorld::ConstPtr& ptr)
    {
        auto found = std::find_if(
            mEmitters.begin(), mEmitters.end(), [&ptr](const Emitter& emitter) { return emitter.mPtr == ptr; });
        if (found != mEmitters.end())
            mEmitters.erase(found);
    }

    void Ripples::updateEmitterPtr(const MWWorld::ConstPtr& old, const MWWorld::ConstPtr& ptr)
    {
        for (Emitter& emitter : mEmitters)
        {
            if (emitter.mPtr == old)
            {
                emitter.mPtr = ptr;
                return;
            }
        }
    }

    void Ripples::removeCell(const MWWorld::CellStore* store)
    {
        const MWWorld::ConstPtr player = MWMechanics::getPlayer();
        mEmitters.erase(std::remove_if(mEmitters.begin(), mEmitters.end(),
                            [&](const Emitter& emitter) {
                                return emitter.mPtr.isInCell() && emitter.mPtr.getCell() == store
                                    && emitter.mPtr != player;
                            }),
            mEmitters.end());
    }

    void Ripples::update(float time)
    {
        mTime = time;
        const MWBase::World* world = MWBase::Environment::get().getWorld();
        for (Emitter& emitter : mEmitters)
        {
            // The player has a new pointer after a change of the cell. For the others there is updateEmitterPtr.
            if (emitter.mPtr == world->getPlayerConstPtr())
                emitter.mPtr = world->getPlayerConstPtr();
            const MWWorld::ConstPtr& ptr = emitter.mPtr;
            const osg::Vec3f pos = ptr.getRefData().getPosition().asVec3();
            if ((pos - emitter.mLastEmitPosition).length2() <= 10.f * 10.f)
                continue;
            if ((world->isUnderwater(ptr.getCell(), pos) && !world->isSubmerged(ptr)) || world->isWalkingOnWater(ptr))
            {
                emitter.mLastEmitPosition = pos;
                emit(pos);
            }
        }
    }

    void Ripples::emit(const osg::Vec3f& pos)
    {
        if (!mDraw)
            return;
        const float angle = Misc::Rng::rollProbability() * 2.f * osg::PIf - osg::PIf;
        const vsg::vec4 ripple(pos.x(), pos.y(), angle, mTime);
        if (mRipples.size() < sMaxRipples)
            mRipples.push_back(ripple);
        else
            mRipples[mNext] = ripple;
        mNext = (mNext + 1) % sMaxRipples;
        mLastBirth = mTime;
        mChanged = true;
    }

    void Ripples::clear()
    {
        mRipples.clear();
        mNext = 0;
        mChanged = true;
    }

    void Ripples::publish()
    {
        if (!mDraw)
            return;
        if (!mRipples.empty() && mTime - mLastBirth > mLifetime)
            clear();
        if (mChanged)
        {
            mChanged = false;
            for (size_t i = 0; i < mRipples.size(); ++i)
                mData->at(i + 1) = mRipples[i];
            mData->dirty();
            mDraw->instanceCount = static_cast<uint32_t>(mRipples.size());
            static_cast<vsg::Switch&>(*mNode).setAllChildren(!mRipples.empty());
        }
        if (!mRipples.empty())
        {
            const size_t count = mFrames->children.size();
            const size_t frame = static_cast<size_t>(mTime / sAnimationLength * count) % count;
            for (size_t i = 0; i < count; ++i)
                mFrames->children[i].mask = i == frame ? vsg::MASK_ALL : vsg::MASK_OFF;
        }
    }
}
