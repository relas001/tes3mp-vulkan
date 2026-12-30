#include "particle.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>

#include <vsg/nodes/Switch.h>
#include <vsg/nodes/DepthSorted.h>
#include <vsg/nodes/CullGroup.h>
#include <vsg/nodes/CullNode.h>
#include <vsg/commands/Dispatch.h>

#include <components/animation/bones.hpp>
#include <components/animation/context.hpp>
#include <components/animation/range.hpp>
#include <components/animation/transform.hpp>
#include <components/misc/rng.hpp>
#include <components/vsgutil/computetransform.hpp>
#include <components/vsgutil/id.hpp>
#include <components/vsgutil/nodepath.hpp>
#include <components/vsgutil/traverse.hpp>
#include <components/nifvsg/particle.hpp>

#include "anim.hpp"

namespace vsgAdapters
{
    float getParticlesPerSecond(const NifVsg::NiParticleSystemController& partctrl)
    {
        if (partctrl.noAutoAdjust())
            return partctrl.mBirthRate;
        else if (partctrl.mLifetime == 0 && partctrl.mLifetimeVariation == 0)
            return 0.f;
        else
            return (partctrl.mParticles.size() / (partctrl.mLifetime + partctrl.mLifetimeVariation / 2));
    }

    Pipeline::Data::EmitArgs handleEmitterData(const NifVsg::NiParticleSystemController& partctrl)
    {
        Pipeline::Data::EmitArgs data{
            .offsetRandom = { toVsg(partctrl.mEmitterDimensions), 0 },
            .direction = { partctrl.mPlanarAngle, partctrl.mPlanarAngleVariation, partctrl.mDeclination, partctrl.mDeclinationVariation },
            .velocityLifetime = { partctrl.mSpeed, partctrl.mSpeedVariation, partctrl.mLifetime, partctrl.mLifetimeVariation }
        };
        return data;
    }

    void handleInitialParticles(vsg::Array<Pipeline::Data::Particle>& array, const NifVsg::NiParticlesData& data,
        const NifVsg::NiParticleSystemController& partctrl)
    {
        // Only the first ones are alive. The files contain garbage behind them, and a particle with a NaN as its
        // lifespan would never die. All others stay zero, which means dead.
        const int alive = std::min<int>(data.mActiveCount, static_cast<int>(partctrl.mParticles.size()));
        for (int i = 0; i < data.mNumParticles; ++i)
        {
            auto& out = array.at(i);
            out = {};
            if (i >= alive)
                continue;
            const auto& in = partctrl.mParticles[i];
            if (!(in.mLifespan > 0.f) || in.mCode >= data.mVertices.size())
                continue;
            float size = partctrl.mInitialSize;
            if (in.mCode < data.mSizes.size())
                size *= data.mSizes[in.mCode];
            out.positionSize = vsg::vec4(toVsg(data.mVertices[in.mCode]), size);
            out.velocityAge = vsg::vec4(toVsg(in.mVelocity), std::max(0.f, in.mAge));
            out.maxAge.x = in.mLifespan;
            out.color = vsg::vec4(1.f, 1.f, 1.f, 1.f);
        }
    }

    vsg::ref_ptr<vsg::Data> createColorCurve(const NifVsg::NiColorData& clrdata)
    {
        // The time of the keys is relative to the lifetime of the particle
        auto channel = handleInterpolatedKeyframes<vsg::vec4>(clrdata.mKeyMap);
        const int numSteps = 128;
        auto data = vsg::vec4Array::create(numSteps, vsg::Data::Properties(VK_FORMAT_R32G32B32A32_SFLOAT));
        for (int i = 0; i < numSteps; ++i)
            data->at(i) = channel->value((i + 0.5f) / numSteps);
        return data;
    }

    class GetNodeBounds : public vsgUtil::TTraverse<vsg::Node>
    {
    public:
        std::vector<vsg::dsphere*> nodeBounds;
        using vsg::Visitor::apply;
        void apply(vsg::DepthSorted& node) override
        {
            nodeBounds.push_back(&node.bound);
            node.traverse(*this);
        }
         void apply(vsg::CullNode& node) override
        {
            nodeBounds.push_back(&node.bound);
            node.traverse(*this);
        }
        void apply(vsg::CullGroup& node) override
        {
            nodeBounds.push_back(&node.bound);
            node.traverse(*this);
        }
    };

    class LinkParticleSystem : public vsg::Visitor
    {
        ParticleSystem& mParticleSystem;
        vsgUtil::AccumulatePath<const Anim::Transform*> mTransformPath;
        vsgUtil::AccumulatePath<const vsg::Switch*> mSwitchPath;
        bool mCollectEmitters = false;
    public:
        bool foundEmitterNode = false;
        bool foundParticleNode = false;

        LinkParticleSystem(vsgAdapters::ParticleSystem& p)
            : mParticleSystem(p)
        {
            overrideMask = vsg::MASK_ALL;
        }
        // Adds a node to the path without looking at its ID
        void enter(vsg::Node& node)
        {
            if (auto trans = dynamic_cast<Anim::Transform*>(&node))
                mTransformPath.path.emplace_back(trans);
            else if (auto sw = dynamic_cast<vsg::Switch*>(&node))
                mSwitchPath.path.emplace_back(sw);
        }

        using vsg::Visitor::apply;
        void apply(vsg::Switch& sw) override
        {
            auto ppn = mSwitchPath.pushPop(&sw);
            checkAndTraverse(sw);
        }
        void apply(vsg::Transform& node) override
        {
            if (auto trans = dynamic_cast<Anim::Transform*>(&node))
            {
                auto ppn = mTransformPath.pushPop(trans);
                checkAndTraverse(node);
            }
            else
            {
                checkAndTraverse(node);
            }
        }
        void apply(vsg::Node& node) override
        {
            checkAndTraverse(node);
        }

        void checkAndTraverse(vsg::Node& node)
        {
            if (auto id = vsgUtil::ID::get(node))
            {
                int index = id->id;
                if (index == mParticleSystem.mEmitterNodeIndex)
                {
                    foundEmitterNode = true;
                    mParticleSystem.mSwitches = mSwitchPath.path;
                    if (mParticleSystem.mArrayEmitter)
                    {
                        mCollectEmitters = true;
                        node.traverse(*this);
                        mCollectEmitters = false;
                    }
                    else
                    {
                        mParticleSystem.mPathsToEmitters = { mTransformPath.path };
                    }
                }
                else if (index == mParticleSystem.mParticleNodeIndex)
                {
                    foundParticleNode = true;
                    mParticleSystem.mPathToParticle = mTransformPath.path;

                    GetNodeBounds getBounds;
                    node.accept(getBounds);

                    if (getBounds.nodeBounds.empty())
                    {
                        std::cerr << "!LinkParticleSystem::foundNodeBounds" << std::endl;
                    }
                    else
                    {
                        mParticleSystem.mInitialBound = *getBounds.nodeBounds.front();
                        mParticleSystem.mDynamicBounds = getBounds.nodeBounds;
                    }
                }
                else if (mCollectEmitters)
                {
                    mParticleSystem.mPathsToEmitters.push_back(mTransformPath.path);
                    node.traverse(*this);
                }
                else
                    node.traverse(*this);
            }
            else
                node.traverse(*this);
        }
    };

    float ParticleSystem::calculateRadius(const NifVsg::NiParticleSystemController& partctrl)
    {
        // The size is half of the width, see PARTICLE in default/main.vert
        return calculateMaxLifetime(partctrl) * (partctrl.mSpeed + partctrl.mSpeedVariation) + std::max(partctrl.mEmitterDimensions.x(), std::max(partctrl.mEmitterDimensions.y(), partctrl.mEmitterDimensions.z())) + partctrl.mInitialSize;
    }

    float ParticleSystem::calculateMaxLifetime(const NifVsg::NiParticleSystemController& partctrl)
    {
        return partctrl.mLifetime + partctrl.mLifetimeVariation;
    }

    ParticleSystem::ParticleSystem(const NifVsg::NiParticleSystemController& partctrl, int particleNodeIndex, bool worldSpace)
        : mWorldSpace(worldSpace)
        , mParticleNodeIndex(particleNodeIndex)
    {
        mMaxLifetime = calculateMaxLifetime(partctrl);
        mParticlesPerSecond = getParticlesPerSecond(partctrl);

        if (partctrl.mTimeStop <= partctrl.mEmitStopTime && partctrl.mTimeStart >= partctrl.mEmitStartTime)
            active = Anim::make_constant(true);
        else
        {
            active = Anim::make_channel<Anim::Range>(partctrl.mEmitStartTime, partctrl.mEmitStopTime);
            addExtrapolatorIfRequired(partctrl, active, partctrl.mEmitStartTime, partctrl.mEmitStopTime);
        }

        if (partctrl.recType == NifVsg::RC_NiBSPArrayController)
            mArrayEmitter = true;
        if (!partctrl.mEmitter.empty())
            mEmitterNodeIndex = partctrl.mEmitter->recIndex;
    }

    void ParticleSystem::apply(vsg::Value<Pipeline::Data::FrameArgs>& val, float time)
    {
        float dt = mDt.get(time);
        auto& data = val.value();
        data.time.x = dt;
        // The seed of the random numbers has to change in every frame
        data.time.y = mDt.step ? mSteps += dt : time;

        const bool inBox = mBoxSize.x > 0.f;
        if (mWorldSpace || inBox)
        {
            auto worldMatrix = vsgUtil::computeTransform(mLocalToWorld);
            const auto worldToLocal = vsg::inverse_4x3(worldMatrix);
            if (inBox)
            {
                data.boxCenter = worldToLocal * vsg::vec4(mLocalToWorld.front()->translation, 1.f);
                data.boxSize = vsg::vec4(mBoxSize, 0.f);
            }
            // calculate the worldOffset matrix, used by compute shaders to transform the previous frame's particle positions/velocities, leaving a trail of particles behind in local space
            if (mLastWorldMatrix)
                data.worldOffset = worldToLocal * (*mLastWorldMatrix);
            if (mLastWorldMatrix && !inBox)
            {
                // update Cull/DepthSorted bounds to include trailing particles
                mWorldBound.timer += dt;
                auto movement = data.worldOffset * vsg::vec4(0,0,0,1);
                vsg::vec3 movementVec(movement.x, movement.y, movement.z);
                float moved = vsg::length(movementVec);
                const float epsilon = 0.003f;
                if (moved > epsilon)
                {
                    mWorldBound.totalMoved += moved;
                    mWorldBound.moved.emplace_back(mWorldBound.timer + mMaxLifetime, moved);
                }
                while (!mWorldBound.moved.empty() && mWorldBound.timer >= mWorldBound.moved.front().first)
                {
                    mWorldBound.totalMoved -= mWorldBound.moved.front().second;
                    mWorldBound.moved.pop_front();
                }
                updateBounds();
            }
            mLastWorldMatrix = worldMatrix;
        }

        if (active->value(time) && emitterVisible())
        {
            data.emitMatrix = calculateEmitMatrix();
            data.emitCount = vsg::ivec4(calculateEmitCount(dt), 0, mSeed, 0);
        }
        else
            data.emitCount = vsg::ivec4();
    }

    void ParticleSystem::runStep(vsg::Object& target, float time, float dt) const
    {
        auto& self = const_cast<ParticleSystem&>(*this);
        self.mDt.step = dt;
        run(target, time);
        self.mDt.step.reset();
    }

    void ParticleSystem::link(Anim::Context& ctx, vsg::Object&)
    {
        // All systems of a spell run at the same time. With the same random numbers their particles would fly one
        // behind the other. The shader adds the index of the particle and needs the sum as an exact float.
        static std::atomic<unsigned int> sCount{ 0 };
        mSeed = static_cast<int>(sCount.fetch_add(1) % 4096 * 4096);

        LinkParticleSystem visitor(*this);
        // The record IDs are only unique within a model, so don't compare them with the nodes of the skeleton above
        // it
        for (size_t i = 0; i + 1 < ctx.attachmentPath.size(); ++i)
            visitor.enter(*ctx.attachmentPath[i]);
        ctx.attachmentPath.back()->accept(visitor);

        if (mEmitterNodeIndex != -1 && !visitor.foundEmitterNode)
            std::cerr << "!LinkParticleSystem::foundEmitterNode(" << mEmitterNodeIndex << ")" << std::endl;
        if (mParticleNodeIndex != -1 && !visitor.foundParticleNode)
            std::cerr << "!LinkParticleSystem::foundParticleNode(" << mParticleNodeIndex << ")" << std::endl;
        if (mPathsToEmitters.empty())
            mPathsToEmitters.resize(1);

        mLocalToWorld = vsgUtil::path<const Anim::Transform*>(ctx.worldAttachmentPath);
        vsgUtil::addPath(mLocalToWorld, mPathToParticle);
        if (!ctx.worldAttachmentPath.empty())
            mBoxSize = ctx.particleBox;

        if (mPathsToEmitters.size() == 1)
            vsgUtil::trim(mPathsToEmitters[0], mPathToParticle);
        else
        {
            size_t trimCount = 0;
            for (auto& node : mPathToParticle)
            {
                auto itr = mPathsToEmitters.begin();
                for (; itr != mPathsToEmitters.end(); ++itr)
                {
                    if (itr->size() <= trimCount || (*itr)[trimCount] != node)
                        break;
                }
                if (itr != mPathsToEmitters.end())
                    break;
                ++trimCount;
            }
            if (trimCount > 0)
            {
                vsgUtil::trim(mPathToParticle, trimCount);
                for (auto& path : mPathsToEmitters)
                    vsgUtil::trim(path, trimCount);
            }
        }
    }

    int ParticleSystem::calculateEmitCount(float dt)
    {
        // Like osgParticle::ConstantRateCounter
        auto v = dt * mParticlesPerSecond;
        int i = static_cast<int>(v);
        mCarryOver += v - static_cast<float>(i);
        if (mCarryOver > 1.f)
        {
            ++i;
            mCarryOver -= 1.f;
        }
        return i;
    }

    vsg::mat4 ParticleSystem::calculateEmitMatrix()
    {
        const int emitIndex
            = Misc::Rng::rollDice(static_cast<int>(mPathsToEmitters.size()), Misc::Rng::getThreadSeed());
        const auto& pathToEmitter = mPathsToEmitters[emitIndex];
        auto emitterToWorld = vsgUtil::computeTransform(pathToEmitter);
        auto worldToPs = vsg::inverse_4x3(vsgUtil::computeTransform(mPathToParticle));
        auto emitMatrix = worldToPs * emitterToWorld;
        auto pos = vsgUtil::translation(emitMatrix);
        float length = vsg::length(pos);
        if (length > mEmitRadius)
        {
            mEmitRadius = length;
            updateBounds();
        }
        return emitMatrix;
    }

    void ParticleSystem::updateBounds()
    {
        auto bound = mInitialBound;
        bound.radius += mWorldBound.totalMoved + mEmitRadius;
        for (auto& b : mDynamicBounds)
            *b = bound;
    }

    bool ParticleSystem::emitterVisible() const
    {
        for (auto sw : mSwitches)
            for (auto& switchChild : sw->children)
                if (switchChild.mask == vsg::MASK_OFF)
                    return false;
        return true;
    }

    vsg::ref_ptr<vsg::Command> createParticleDispatch(uint32_t numParticles)
    {
        #include <files/shaders/comp/particle/workgroupsize.glsl>
        // Vulkan guarantees a minimum of 128 maxComputeWorkGroupInvocations.
        static_assert(workGroupSizeX <= 128);
        return vsg::Dispatch::create(std::ceil(numParticles/static_cast<float>(workGroupSizeX)), 1, 1);
    }
}
