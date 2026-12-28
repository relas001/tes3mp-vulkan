#ifndef VSGOPENMW_MWANIMATION_ACTOR_H
#define VSGOPENMW_MWANIMATION_ACTOR_H

#include <array>

#include "objectanim.hpp"

namespace MWAnim
{
    struct ActorAngles
    {
        float headYawRadians = 0;
        float headPitchRadians = 0;
        float upperBodyYawRadians = 0;
        float legsYawRadians = 0;
        float bodyPitchRadians = 0;

        /// A relative factor (0-1) that decides if and how much the skeleton should be pitched
        /// to indicate the facing orientation of the character, for ranged weapon aiming.
        float spinePitchFactor = 0;
    };

    /*
     * Manually animates bones.
     */
    class Actor : public ObjectAnimation, public ActorAngles
    {
    public:
        Actor(const Context& ctx);
        ~Actor();
        // Set while aiming or attacking. The neck then follows the camera completely in first person.
        bool accurateAiming = false;

        // Turns the bones on top of the pose. Waits for the pose if that is still pending.
        void manualAnimation(float pitchSpine, float dt);
        void applyPose() override;
        void applyPoseTo(const Anim::Bone& bone) override;
        const Anim::Bone* getHead() { return mHead; }

        virtual void assignBones();

    protected:
        virtual void turnBones(const ActorAngles& angles, float pitchSpine, float dt);

        Anim::Bone* mHead{};
        std::array<Anim::Bone*, 2> mSpine{};
        Anim::Bone* mRoot{};
        // First person arms are only turned by the neck, or they would follow the camera twice
        bool mPitchSpine = true;

    private:
        // The arguments of manualAnimation() for the pending pose
        struct PendingTurn
        {
            ActorAngles angles;
            float pitchSpine = 0;
            float dt = 0;
        };
        PendingTurn mPendingTurn;
        bool mTurnPending = false;
    };
}

#endif
