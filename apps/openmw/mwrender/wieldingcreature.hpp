#ifndef VSGOPENMW_MWRENDER_WIELDINGCREATURE_H
#define VSGOPENMW_MWRENDER_WIELDINGCREATURE_H

#include <components/mwanimation/wielding.hpp>

#include "../mwworld/inventorystore.hpp"
#include "../mwworld/ptr.hpp"

#include "sheath.hpp"

namespace MWRender
{
    // Rebuilds its parts when the equipment changes, like CreatureWeaponAnimation in 0.47
    class WieldingCreature : public MWAnim::Wielding, public MWWorld::InventoryStoreListener
    {
        void addPart(const MWWorld::Ptr& ptr, int slot, const MWAnim::Context& mwctx);
        void addAmmo(const MWWorld::Ptr& ptr, const MWAnim::Context& mwctx);
        void addParts();
        void removeParts();
        void compile();
        std::vector<vsg::Node*> mParts[3];
        MWWorld::Ptr mPtr;
        Sheath mSheath{ *this };

    public:
        WieldingCreature(const MWAnim::Context& mwctx);
        void setup(const MWWorld::Ptr& ptr);
        void update(float dt) override;
        void updateEquipment() override;
        void updateHolstered(Wield w) override;
        void equipmentChanged() override { updateEquipment(); }
    };
}

#endif
