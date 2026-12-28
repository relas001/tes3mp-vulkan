#ifndef VSGOPENMW_MWANIMATION_WIELDING_H
#define VSGOPENMW_MWANIMATION_WIELDING_H

#include <components/animation/animation.hpp>

#include "actor.hpp"

namespace vsg
{
    class Switch;
    class Transform;
}
namespace MWAnim
{
    /*
     * Optionally carries weapons.
     */
    class Wielding : public Actor
    {
    public:
        Wielding(const Context& ctx);
        ~Wielding();

        virtual void updateEquipment() {}

        float weaponAnimationTime = 0.f;

        enum class Wield
        {
            Weapon = 0,
            CarriedLeft = 1,
            Ammo = 2
        };
        void show(Wield w, bool visible);
        bool isShown(Wield w) const;
        // Has to be called after show(). A weapon or a shield that isn't in use goes to the scabbard or to the back, and
        // Wield::Ammo updates the arrows in the quiver.
        virtual void updateHolstered(Wield w) {}
        void update(float dt) override;
        std::vector<const Anim::Transform*> getWieldWorldTransform(Wield w) const;

    protected:
        vsg::Transform* mAttachAmmo{}; // the arrow bone in the model of the weapon
        std::array<vsg::ref_ptr<vsg::Switch>, 3> mSwitches;
        void addSwitch(vsg::ref_ptr<vsg::Node>& node, Wield w);
        // Puts an arrow on the string. bonename is used if the skeleton has such a bone, and its path is returned.
        // Otherwise the arrow goes to mAttachAmmo and gets removed together with the weapon.
        std::vector<vsg::Node*> attachAmmo(
            vsg::ref_ptr<vsg::Node> node, Anim::Animation& controllers, const std::string& bonename);
        Anim::Update mWeaponControllers;
        Anim::Update mStaticControllers;
    };
}

#endif
