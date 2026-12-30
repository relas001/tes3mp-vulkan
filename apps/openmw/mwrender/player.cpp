#include "player.hpp"

#include <vsg/core/Visitor.h>
#include <vsg/maths/transform.h>

#include <components/animation/publishpose.hpp>
#include <components/animation/rotate.hpp>
#include <components/animation/transform.hpp>
#include <components/mwanimation/play.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/projection.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include "env.hpp"

namespace MWRender
{
    Player::Player(
        const MWAnim::Context& mwctx, const MWWorld::Ptr& ptr, ViewMode viewMode)
        : Npc(mwctx, ptr, viewMode, new vsgUtil::SetProjection)
    {
        assignBones();

        mFirstPersonContext = mContext;
    }

    Player::~Player() {}

    vsgUtil::SetProjection* Player::firstPersonRoot()
    {
        return static_cast<vsgUtil::SetProjection*>(mObjectRoot.get());
    }

    void Player::publishRecordPose(uint64_t frame)
    {
        if (auto* root = transform())
            Anim::publishRecordPose(*root, frame);
    }

    void Player::turnBones(const MWAnim::ActorAngles& angles, float pitchSpine, float dt)
    {
        Actor::turnBones(angles, pitchSpine, dt);
        if (mNeck && animation->isRotationControlled(*mNeck))
        {
            if (accurateAiming)
                mAimingFactor = 1.f;
            else
                mAimingFactor = std::max(0.f, mAimingFactor - dt * 0.5f);
            float rotateFactor = 0.75f + 0.25f * mAimingFactor;
            Anim::rotateBone(*mNeck,
                vsg::rotate(getPtr().getRefData().getPosition().rot[0] * rotateFactor, vsg::vec3(-1, 0, 0)),
                firstPersonOffset);
        }
    }

    void Player::setViewMode(Npc::ViewMode m)
    {
        if (mViewMode == m)
            return;
        mViewMode = m;
        if (m == ViewMode::FirstPerson)
            mPartContext = &mFirstPersonContext;
        else
            mPartContext = &mContext;
        // The weight of the race only counts in third person, see Npc::adjustScale
        MWBase::Environment::get().getWorld()->scaleObject(getPtr(), getPtr().getCellRef().getScale());
        rebuild();
        assignBones();
        // The view is switched after the animations of this frame were updated, so the new skeleton would be shown
        // for one frame without a pose. Zero time applies the current one.
        if (animation)
        {
            animation->runAnimation(0.f);
            manualAnimation(getPtr().getRefData().getPosition().rot[0], 0.f);
            update(0.f);
        }
    }

    void Player::assignBones()
    {
        if (mViewMode == ViewMode::FirstPerson)
            mNeck = animation->bones.search("bip01 neck");
        else
            mNeck = {};
        mPitchSpine = mViewMode != ViewMode::FirstPerson; // only the neck turns in first person
        Npc::assignBones();
    }
}
