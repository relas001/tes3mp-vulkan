#ifndef VSGOPENMW_MWRENDER_PLAYER_H
#define VSGOPENMW_MWRENDER_PLAYER_H

#include "npc.hpp"

#include <components/mwanimation/context.hpp>

namespace vsgUtil
{
    class SetProjection;
}
namespace MWRender
{
    /*
     * Supports first person meshes.
     */
    class Player : public Npc
    {
        Anim::Bone* mNeck{};
        float mAimingFactor = 0.f;
        void assignBones() override;
        MWAnim::Context mFirstPersonContext;

    public:
        Player(const MWAnim::Context& mwctx, const MWWorld::Ptr& ptr, ViewMode viewMode = ViewMode::Normal);
        ~Player();
        void turnBones(const MWAnim::ActorAngles& angles, float pitchSpine, float dt) override;
        // turnBones() may only be called once per frame
        void applyPoseTo(const Anim::Bone& bone) override { applyPose(); }
        void setViewMode(Npc::ViewMode m);
        // Set up by RenderManager::setFirstPersonMode
        vsgUtil::SetProjection* firstPersonRoot();
        // Copy the pose for the renderer, see Anim::Transform::recordPose
        void publishRecordPose(uint64_t frame);

        vsg::vec3 firstPersonOffset;
    };
}

#endif
