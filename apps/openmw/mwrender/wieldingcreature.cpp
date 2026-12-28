#include "wieldingcreature.hpp"

#include <typeinfo>

#include <components/animation/context.hpp>
#include <components/mwanimation/attach.hpp>
#include <components/mwanimation/clone.hpp>
#include <components/mwanimation/context.hpp>
#include <components/mwanimation/decorate.hpp>
#include <components/mwanimation/play.hpp>
#include <components/mwanimation/rootbound.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/removechild.hpp>
#include <components/vsgutil/scenechange.hpp>

#include "../mwmechanics/weapontype.hpp"

#include "../mwworld/class.hpp"
#include "../mwworld/inventorystore.hpp"

#include "env.hpp"
#include "transparency.hpp"

namespace MWRender
{
    WieldingCreature::WieldingCreature(const MWAnim::Context& mwctx)
        : Wielding(mwctx)
    {
    }

    void WieldingCreature::setup(const MWWorld::Ptr& ptr)
    {
        mPtr = ptr;
        mSheath.setSkeleton();
        if (mSheath.body().hasSkeleton())
            for (auto& child : skeletonParent()->children)
                mSheath.body().addPart(child);
        addParts();
    }

    void WieldingCreature::addParts()
    {
        addPart(mPtr, MWWorld::InventoryStore::Slot_CarriedRight, mContext);
        addPart(mPtr, MWWorld::InventoryStore::Slot_CarriedLeft, mContext);
        addAmmo(mPtr, mContext);
        mSheath.updateWeapon(mPtr);
        mSheath.updateShield(mPtr, nullptr);
    }

    void WieldingCreature::removeParts()
    {
        mStaticControllers = {};
        autoPlay = {};
        mWeaponControllers = {};
        mAttachAmmo = nullptr;
        mSheath.clear();

        for (auto& path : mParts)
        {
            if (path.empty())
                continue;
            vsgUtil::beforeSceneChange("creature part removed");
            mContext.compileContext->detach(vsg::ref_ptr{ path.back() });
            if (path.size() >= 2)
                if (auto group = (*(path.rbegin() + 1))->cast<vsg::Group>())
                    vsgUtil::removeChild(group, path.back());
            path.clear();
        }
    }

    void WieldingCreature::update(float dt)
    {
        Wielding::update(dt);
        mSheath.update(dt);
    }

    void WieldingCreature::addPart(const MWWorld::Ptr& ptr, int slot, const MWAnim::Context& mwctx)
    {
        const MWWorld::InventoryStore& inv = ptr.getClass().getInventoryStore(ptr);
        MWWorld::ConstContainerStoreIterator it = inv.getSlot(slot);

        if (it == inv.end())
            return;

        MWWorld::ConstPtr item = *it;

        std::string bonename;
        std::string model = item.getClass().getModel(item);
        if (slot == MWWorld::InventoryStore::Slot_CarriedRight)
        {
            if (item.getTypeName() == typeid(ESM::Weapon).name())
            {
                int type = item.get<ESM::Weapon>()->mBase->mData.mType;
                bonename = MWMechanics::getWeaponType(type)->mAttachBone;
                if (bonename != "Weapon Bone")
                {
                    auto b = animation->bones.search(bonename);
                    if (!b)
                        bonename = "Weapon Bone";
                }
            }
            else
                bonename = "Weapon Bone";
        }
        else
        {
            bonename = "Shield Bone";
            if (item.getTypeName() == typeid(ESM::Armor).name())
                model = getShieldMesh(item, nullptr);
        }

        auto node = mwctx.readNode(model);
        auto result = MWAnim::decorate(node, {});
        addEnv(node, item, getTransparency(*this));
        if (slot == MWWorld::InventoryStore::Slot_CarriedRight)
        {
            mAttachAmmo = result.placeholders.attachAmmo;
            addSwitch(node, Wield::Weapon);
        }
        else
            addSwitch(node, Wield::CarriedLeft);

        int i = (slot == MWWorld::InventoryStore::Slot_CarriedRight) ? static_cast<int>(Wield::Weapon)
                                                                     : static_cast<int>(Wield::CarriedLeft);

        mParts[i] = MWAnim::attachNode(node, animation->bones, bonename);
        if (mParts[i].empty())
            return;

        Anim::Context ctx{ { transform() }, mParts[i], &animation->bones, &mwctx.mask };
        Anim::Update* dst = &mStaticControllers;
        if (slot == MWWorld::InventoryStore::Slot_CarriedRight)
            dst = &mWeaponControllers;

        auto offset = autoPlay.maxPhaseGroup();
        result.link(ctx, [this, &dst, offset](const Anim::Controller* ctrl, vsg::Object* o) {
            if (ctrl->hints.autoPlay)
                autoPlay.add(ctrl, o, offset);
            else
                dst->add(ctrl, o);
        });
    }

    void WieldingCreature::addAmmo(const MWWorld::Ptr& ptr, const MWAnim::Context& mwctx)
    {
        // The arrow is hidden until the bow is drawn
        show(Wield::Ammo, false);
        const MWWorld::InventoryStore& inv = ptr.getClass().getInventoryStore(ptr);
        auto ammo = inv.getSlot(MWWorld::InventoryStore::Slot_Ammunition);
        if (ammo == inv.end() || mParts[static_cast<int>(Wield::Weapon)].empty())
            return;
        auto node = mwctx.readNode(ammo->getClass().getModel(*ammo));
        auto result = MWAnim::cloneIfRequired(node);
        addEnv(node, getGlowColor(*ammo), getTransparency(*this));
        mParts[static_cast<int>(Wield::Ammo)] = attachAmmo(node, result, getAmmoBone(inv));
        show(Wield::Ammo, isShown(Wield::Weapon) && isLoadedCrossbow(inv));
    }

    void WieldingCreature::updateHolstered(Wield w)
    {
        bool changed = false;
        if (w == Wield::Weapon)
            changed = mSheath.updateWeapon(mPtr);
        else if (w == Wield::CarriedLeft)
            changed = mSheath.updateShield(mPtr, nullptr);
        else
            mSheath.updateQuiver(mPtr);
        if (changed)
            compile();
    }

    void WieldingCreature::updateEquipment()
    {
        removeParts();
        addParts();
        compile();
    }

    void WieldingCreature::compile()
    {
        // A new actor is compiled together with its parts in Scene::compilePending
        if (!MWAnim::rootPendingCompile(*node()) && !mContext.compileContext->compile(node()))
            removeParts();
        else if (getTransparency(*this) < 1.f)
            ensureTransparentPipelines(*this);
    }
}
