#include "actor.hpp"

#include <vsg/maths/transform.h>

#include <components/animation/bones.hpp>
#include <components/animation/rotate.hpp>

#include "play.hpp"

namespace MWAnim
{
    Actor::Actor(const Context& ctx)
        : ObjectAnimation(ctx)
    {
    }

    Actor::~Actor() {}

    void Actor::manualAnimation(float pitchSpine, float dt)
    {
        if (animation->posePending())
        {
            mPendingTurn = { *this, pitchSpine, dt };
            mTurnPending = true;
        }
        else
            turnBones(*this, pitchSpine, dt);
    }

    void Actor::applyPose()
    {
        if (!animation || !animation->applyPose() || !mTurnPending)
            return;
        mTurnPending = false;
        turnBones(mPendingTurn.angles, mPendingTurn.pitchSpine, mPendingTurn.dt);
    }

    // The update threads do all bones again, with the same result
    void Actor::applyPoseTo(const Anim::Bone& bone)
    {
        if (!animation || !animation->posePending())
            return;
        animation->applyPoseTo(bone.path);
        if (mTurnPending)
            turnBones(mPendingTurn.angles, mPendingTurn.pitchSpine, mPendingTurn.dt);
    }

    void Actor::turnBones(const ActorAngles& angles, float pitchSpine, float dt)
    {
        const float epsilon = 0.001f;
        float yawOffset = 0;
        if (mRoot)
        {
            bool enable = std::abs(angles.legsYawRadians) > epsilon || std::abs(angles.bodyPitchRadians) > epsilon;
            if (enable && animation->isRotationControlled(*mRoot))
            {
                Anim::rotateBone(*mRoot,
                    vsg::rotate(angles.bodyPitchRadians, { 1, 0, 0 }) * vsg::rotate(angles.legsYawRadians, { 0, 0, 1 }));
                yawOffset = angles.legsYawRadians;
            }
        }
        if (mSpine[0])
        {
            float yaw = angles.upperBodyYawRadians - yawOffset;
            bool enable = std::abs(yaw) > epsilon;
            if (enable && animation->isRotationControlled(*mSpine[0]))
            {
                Anim::rotateBone(*mSpine[0], vsg::rotate(yaw, { 0, 0, 1 }));
                yawOffset = angles.upperBodyYawRadians;
            }
        }
        if (mHead)
        {
            float yaw = angles.headYawRadians - yawOffset;
            bool enable = (std::abs(angles.headPitchRadians) > epsilon || std::abs(yaw) > epsilon);
            if (enable && animation->isRotationControlled(*mHead))
                Anim::rotateBone(*mHead,
                    vsg::rotate(yaw, { 0, 0, 1 }) * vsg::rotate(angles.headPitchRadians, { 1, 0, 0 }));
        }

        if (angles.spinePitchFactor == 0 || !mPitchSpine)
            return;
        pitchSpine += angles.bodyPitchRadians;
        for (auto& spine : mSpine)
        {
            if (!spine || !animation->isRotationControlled(*spine))
                continue;
            Anim::rotateBone(*spine, vsg::rotate(pitchSpine * angles.spinePitchFactor / 2, { -1, 0, 0 }));
        }
    }

    void Actor::assignBones()
    {
        auto& bones = animation->bones;
        mHead = bones.search("bip01 head");
        mSpine[0] = bones.search("bip01 spine1");
        mSpine[1] = bones.search("bip01 spine2");
        mRoot = bones.search("bip01");
    }
}
