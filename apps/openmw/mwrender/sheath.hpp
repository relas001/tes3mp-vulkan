#ifndef VSGOPENMW_MWRENDER_SHEATH_H
#define VSGOPENMW_MWRENDER_SHEATH_H

#include <string>
#include <vector>

#include <vsg/core/ref_ptr.h>

#include <components/animation/animation.hpp>
#include <components/animation/autoplay.hpp>

#include "bodyfit.hpp"

namespace vsg
{
    class Node;
    class Switch;
}
namespace ESM
{
    struct NPC;
}
namespace MWWorld
{
    class ConstPtr;
    class InventoryStore;
    class Ptr;
}
namespace MWAnim
{
    struct Context;
    class Wielding;
}
namespace MWRender
{
    // Settings
    bool weaponSheathing();
    bool shieldSheathing();

    // The model of the weapon on the back, empty without weapon sheathing
    std::string getSheathedWeaponMesh(const MWWorld::ConstPtr& weapon);

    // The model of a shield in the hand, empty if it has none. npc is null for creatures.
    std::string getShieldMesh(const MWWorld::ConstPtr& shield, const ESM::NPC* npc);
    // Same, but also empty if the shield has a sheath model that hides it
    std::string getSheathedShieldMesh(
        const MWWorld::ConstPtr& shield, const ESM::NPC* npc, const MWAnim::Context& context);

    // Whether the shield or the torch is visible in the hand with this type of weapon
    bool isCarriedLeftVisible(const MWWorld::Ptr& ptr, MWAnim::Wielding& actor, int weaponType);
    bool useShieldAnimations(const MWWorld::Ptr& ptr, MWAnim::Wielding& actor);

    // Crossbows start out with a bolt attached
    bool isLoadedCrossbow(const MWWorld::InventoryStore& inv);
    // The bone in the skeleton for the ammo of the current weapon
    std::string getAmmoBone(const MWWorld::InventoryStore& inv);

    // Weapons and shields that aren't in use, in the scabbard or on the back, and the arrows in the quiver. Based on
    // ActorAnimation of OpenMW.
    class Sheath
    {
    public:
        explicit Sheath(MWAnim::Wielding& actor);
        ~Sheath();

        // These return true if the actor has to be compiled
        bool updateWeapon(const MWWorld::Ptr& ptr);
        bool updateShield(const MWWorld::Ptr& ptr, const ESM::NPC* npc);
        // Shows as many arrows as there are left. This doesn't need a compile.
        void updateQuiver(const MWWorld::Ptr& ptr);

        void clear();
        void update(float dt);

        // Has to be called before the skeleton is animated
        void setSkeleton();
        // Sheathed items lie on these parts of the actor. Call place() after changing them.
        BodyFit& body() { return mBody; }
        void place() { mWeapon.placed = mShield.placed = false; }

    private:
        struct Part
        {
            std::vector<vsg::Node*> path;
            std::vector<BodyFit::Item> items;
            // Finding the place on the body takes a while. It is done in the next update when somebody sees the actor,
            // that way a crowd doesn't stop the game when it is loaded.
            bool placed = true;
            // Controllers that start on their own use the time of the game, all others stay at the beginning. This
            // is how OpenMW does it.
            Anim::AutoPlay autoPlay;
            Anim::Update controllers;
        };
        bool attach(Part& part, std::vector<Anim::Animation> animations, const std::string& bonename,
            vsg::ref_ptr<vsg::Node> group = {});
        bool attachThrown(const MWWorld::ConstPtr& weapon);
        bool remove(Part& part);

        MWAnim::Wielding& mActor;
        BodyFit mBody;
        float mFitTime = 0.f;
        Part mWeapon;
        Part mShield;
        std::vector<vsg::ref_ptr<vsg::Switch>> mArrows;
    };
}

#endif
