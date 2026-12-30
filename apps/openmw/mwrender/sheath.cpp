#include "sheath.hpp"

#include <algorithm>
#include <cmath>
#include <typeinfo>

#include <vsg/maths/box.h>
#include <vsg/maths/transform.h>
#include <vsg/nodes/Switch.h>

#include <components/animation/clone.hpp>
#include <components/animation/context.hpp>
#include <components/animation/skin.hpp>
#include <components/debug/debuglog.hpp>
#include <components/misc/stringops.hpp>
#include <components/mwanimation/attach.hpp>
#include <components/mwanimation/clone.hpp>
#include <components/mwanimation/context.hpp>
#include <components/mwanimation/play.hpp>
#include <components/mwanimation/rootbound.hpp>
#include <components/mwanimation/wielding.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/name.hpp>
#include <components/vsgutil/removechild.hpp>
#include <components/vsgutil/scenechange.hpp>
#include <components/vsgutil/searchbyname.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include "../mwmechanics/actorutil.hpp"
#include "../mwmechanics/creaturestats.hpp"
#include "../mwmechanics/drawstate.hpp"
#include "../mwmechanics/weapontype.hpp"

#include "../mwworld/class.hpp"
#include "../mwworld/esmstore.hpp"
#include "../mwworld/inventorystore.hpp"

#include "env.hpp"
#include "transparency.hpp"

namespace
{
    using Wield = MWAnim::Wielding::Wield;

    bool isNamed(const vsg::Node& node, const std::string& name)
    {
        return Misc::StringUtils::ciEqual(vsgUtil::getName(node), name);
    }

    bool exists(const std::string& file)
    {
        return MWBase::Environment::get().getResourceSystem()->getVFS()->exists(file);
    }

    // The model for a weapon or a shield in its sheath, some mods have them
    std::string sheathModel(std::string mesh)
    {
        if (mesh.size() < 4)
            return {};
        return mesh.replace(mesh.size() - 4, 4, "_sh.nif");
    }

    // The nodes from the root to the first node with this name
    class FindPath : public vsg::ConstVisitor
    {
    public:
        explicit FindPath(const std::string& name)
            : mName(name)
        {
            overrideMask = vsg::MASK_ALL;
        }
        void apply(const vsg::Node& node) override
        {
            if (found)
                return;
            path.push_back(&node);
            found = isNamed(node, mName);
            node.traverse(*this);
            if (!found)
                path.pop_back();
        }
        std::vector<const vsg::Node*> path;
        bool found = false;

    private:
        std::string mName;
    };

    std::vector<const vsg::Node*> findPath(const vsg::Node& model, const std::string& name)
    {
        FindPath visitor(name);
        model.accept(visitor);
        return visitor.path;
    }

    const ESM::WeaponType* getWeaponType(const MWWorld::ConstPtr& weapon)
    {
        return MWMechanics::getWeaponType(weapon.get<ESM::Weapon>()->mBase->mData.mType);
    }

    // The arrows for this weapon. Throwing weapons don't use ammo, the next one of them hangs on the belt.
    MWWorld::ConstPtr getAmmo(const MWWorld::ConstPtr& weapon, const MWWorld::InventoryStore& inv)
    {
        const ESM::WeaponType* type = getWeaponType(weapon);
        if (type->mWeaponClass == ESM::WeaponType::Thrown)
            return weapon;
        auto ammo = inv.getSlot(MWWorld::InventoryStore::Slot_Ammunition);
        if (ammo == inv.end() || ammo->getTypeName() != typeid(ESM::Weapon).name()
            || ammo->get<ESM::Weapon>()->mBase->mData.mType != type->mAmmoType)
            return {};
        return *ammo;
    }

    // The hand holds throwing knives next to the point, which is the narrow end. Some models are normal daggers, there
    // it is the other way round.
    bool isPointAtStart(const std::vector<vsg::vec3>& points, const vsg::box& box, int length, int width)
    {
        const float part = (box.max[length] - box.min[length]) / 6.f;
        vsg::box start, end;
        for (const vsg::vec3& point : points)
        {
            if (point[length] < box.min[length] + part)
                start.add(point);
            if (point[length] > box.max[length] - part)
                end.add(point);
        }
        return end.max[width] - end.min[width] > 0.5f * (start.max[width] - start.min[width]);
    }

    // No mod has a place for throwing weapons, so these need one on the body in any case
    MWRender::BodyFit::Fit getFit(bool thrown = false)
    {
        using Fit = MWRender::BodyFit::Fit;
        static const bool always = Settings::Manager::getBool("fit sheathed items", "Game");
        return always ? Fit::Always : thrown ? Fit::Once : Fit::None;
    }

    const ESM::NPC* getNpc(const MWWorld::ConstPtr& ptr)
    {
        return ptr.getClass().isNpc() ? ptr.get<ESM::NPC>()->mBase : nullptr;
    }

    // A shield fits to lockpicks and probes as well
    bool isOneHanded(const MWWorld::ConstPtr& weapon)
    {
        const std::string& type = weapon.getTypeName();
        if (type == typeid(ESM::Weapon).name())
            return !(getWeaponType(weapon)->mFlags & ESM::WeaponType::TwoHanded);
        return type == typeid(ESM::Lockpick).name() || type == typeid(ESM::Probe).name();
    }
}

namespace MWRender
{
    bool weaponSheathing()
    {
        static const bool value = Settings::Manager::getBool("weapon sheathing", "Game");
        return value;
    }

    bool shieldSheathing()
    {
        static const bool value = Settings::Manager::getBool("shield sheathing", "Game");
        return value;
    }

    std::string getSheathedWeaponMesh(const MWWorld::ConstPtr& weapon)
    {
        if (!weaponSheathing() || weapon.getTypeName() != typeid(ESM::Weapon).name())
            return {};
        const std::string mesh = weapon.getClass().getModel(weapon);
        const std::string scabbard = sheathModel(mesh);
        return exists(scabbard) ? scabbard : mesh;
    }

    std::string getShieldMesh(const MWWorld::ConstPtr& shield, const ESM::NPC* npc)
    {
        const std::string ground = shield.getClass().getModel(shield);
        const auto& parts = shield.get<ESM::Armor>()->mBase->mParts.mParts;
        // The model is one of the body parts, the one on the ground is the fallback
        if (parts.empty())
            return ground;
        const auto& store = MWBase::Environment::get().getWorld()->getStore().get<ESM::BodyPart>();
        const bool female = npc && !npc->isMale();
        for (const auto& part : parts)
        {
            if (part.mPart != ESM::PRT_Shield)
                continue;
            const std::string& name = female && !part.mFemale.empty() ? part.mFemale : part.mMale;
            if (name.empty())
                continue;
            const ESM::BodyPart* bodypart = store.search(name);
            const bool valid = bodypart && bodypart->mData.mType == ESM::BodyPart::MT_Armor;
            if (valid && !bodypart->mModel.empty())
                return "meshes\\" + bodypart->mModel;
            if (!valid && npc)
                return {};
        }
        return npc ? std::string() : ground;
    }

    std::string getSheathedShieldMesh(
        const MWWorld::ConstPtr& shield, const ESM::NPC* npc, const MWAnim::Context& context)
    {
        std::string mesh = getShieldMesh(shield, npc);
        const std::string sheath = sheathModel(mesh);
        if (sheath.empty() || !exists(sheath))
            return mesh;
        auto node = context.readNode(sheath);
        if (!vsgUtil::SearchByName::search(*node, "Bip01 Sheath",
                [](const std::string& a, const std::string& b) { return Misc::StringUtils::ciEqual(a, b); }))
            return {};
        return mesh;
    }

    bool isCarriedLeftVisible(const MWWorld::Ptr& ptr, MWAnim::Wielding& actor, int weaponType)
    {
        // Shields/torches shouldn't be visible during any operation involving two hands
        // There seems to be no text keys for this purpose, except maybe for "[un]equip start/stop",
        // but they are also present in weapon drawing animation.
        const bool visible = !(MWMechanics::getWeaponType(weaponType)->mFlags & ESM::WeaponType::TwoHanded);
        const MWWorld::Class& cls = ptr.getClass();
        if (!shieldSheathing() || !cls.hasInventoryStore(ptr) || weaponType == ESM::Weapon::Spell)
            return visible;

        const bool firstPerson = ptr == MWMechanics::getPlayer() && ptr.isInCell()
            && MWBase::Environment::get().getWorld()->isFirstPerson();
        if (!firstPerson && !(actor.animation && actor.animation->bones.search("Bip01 AttachShield")))
            return visible;

        const MWWorld::InventoryStore& inv = cls.getInventoryStore(ptr);
        auto shield = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
        if (shield == inv.end() || shield->getTypeName() != typeid(ESM::Armor).name()
            || getSheathedShieldMesh(*shield, getNpc(ptr), actor.context()).empty())
            return visible;

        if (cls.getCreatureStats(ptr).getDrawState() != MWMechanics::DrawState_Weapon)
            return false;
        auto weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end())
            return visible;
        return isOneHanded(*weapon);
    }

    bool useShieldAnimations(const MWWorld::Ptr& ptr, MWAnim::Wielding& actor)
    {
        const MWWorld::Class& cls = ptr.getClass();
        if (!shieldSheathing() || !actor.animation || !cls.hasInventoryStore(ptr))
            return false;
        if (actor.animation->getTextKeyTime("shield: equip attach") < 0
            || actor.animation->getTextKeyTime("shield: unequip detach") < 0)
            return false;

        const MWWorld::InventoryStore& inv = cls.getInventoryStore(ptr);
        auto weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        auto shield = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
        return weapon != inv.end() && shield != inv.end() && shield->getTypeName() == typeid(ESM::Armor).name()
            && !getSheathedShieldMesh(*shield, getNpc(ptr), actor.context()).empty() && isOneHanded(*weapon);
    }

    bool isLoadedCrossbow(const MWWorld::InventoryStore& inv)
    {
        auto weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        return weapon != inv.end() && weapon->getTypeName() == typeid(ESM::Weapon).name()
            && weapon->get<ESM::Weapon>()->mBase->mData.mType == ESM::Weapon::MarksmanCrossbow
            && !getAmmo(*weapon, inv).isEmpty();
    }

    std::string getAmmoBone(const MWWorld::InventoryStore& inv)
    {
        auto weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end() || weapon->getTypeName() != typeid(ESM::Weapon).name())
            return {};
        const int ammoType = getWeaponType(*weapon)->mAmmoType;
        return ammoType == ESM::Weapon::None ? std::string()
                                             : MWMechanics::getWeaponType(ammoType)->mAttachBone;
    }

    Sheath::Sheath(MWAnim::Wielding& actor)
        : mActor(actor)
    {
    }

    Sheath::~Sheath() = default;

    void Sheath::clear()
    {
        remove(mWeapon);
        remove(mShield);
        mArrows.clear();
    }

    void Sheath::setSkeleton()
    {
        if (weaponSheathing() || shieldSheathing())
            mBody.setSkeleton(mActor.animation->bones);
    }

    void Sheath::update(float dt)
    {
        const bool seen = !Anim::sSkinSkipSink;
        std::vector<BodyFit::Item*> newItems;
        for (Part* part : { &mWeapon, &mShield })
        {
            if (part->placed || !seen)
                continue;
            for (BodyFit::Item& item : part->items)
                if (item.fit != BodyFit::Fit::None)
                    newItems.push_back(&item);
            part->placed = true;
        }
        mBody.place(newItems);

        // The items don't have to follow the body in every frame, and not at all if nobody sees the actor
        mFitTime += dt;
        const bool fit = seen && (dt == 0.f || mFitTime > 0.012f);
        for (Part* part : { &mWeapon, &mShield })
        {
            // Skins need the final place
            if (fit)
                for (BodyFit::Item& item : part->items)
                    BodyFit::update(item, mFitTime);
            part->autoPlay.update(dt);
            part->controllers.update(0.f, dt);
        }
        if (fit)
            mFitTime = 0.f;
    }

    bool Sheath::remove(Part& part)
    {
        part.autoPlay.clear();
        part.controllers.clear();
        part.items.clear();
        if (part.path.empty())
            return false;
        if (!MWAnim::rootOutsideRecord(*mActor.node()))
            vsgUtil::beforeSceneChange("holstered removed");
        mActor.context().compileContext->detach(vsg::ref_ptr{ part.path.back() });
        if (mActor.animation->bones.attached)
        {
            if (part.path.size() >= 2)
                if (auto parent = dynamic_cast<vsg::Group*>(*(part.path.rbegin() + 1)))
                    vsgUtil::removeChild(parent, part.path.back());
        }
        else
            vsgUtil::prune<vsg::Group>(part.path, mActor.skeletonParent());
        part.path.clear();
        return true;
    }

    // The group holds the items if there is more than one
    bool Sheath::attach(Part& part, std::vector<Anim::Animation> animations, const std::string& bonename,
        vsg::ref_ptr<vsg::Node> group)
    {
        auto& bones = mActor.animation->bones;
        Anim::Bone* bone = bones.search(bonename);
        if (part.items.empty() || !bone)
        {
            part.items.clear();
            return false;
        }
        vsg::ref_ptr<vsg::Node> node = group;
        if (!node)
            node = part.items.front().transform;
        auto path = bones.attached ? MWAnim::attachNode(node, bones, bonename)
                                   : MWAnim::attachBonesAndNode(node, *mActor.skeletonParent(), bones, bonename);
        part.path = path;
        for (BodyFit::Item& item : part.items)
        {
            item.bone = vsg::ref_ptr{ bone->node() };
            BodyFit::update(item, 0.f);
        }
        part.placed = false;

        Anim::Context ctx{ { mActor.transform() }, path, &bones, &mActor.context().mask };
        for (auto& result : animations)
        {
            // Every file has its own phase groups
            const int offset = part.autoPlay.maxPhaseGroup();
            result.link(ctx, [&part, offset](const Anim::Controller* ctrl, vsg::Object* o) {
                if (ctrl->hints.autoPlay)
                    part.autoPlay.add(ctrl, o, offset);
                else
                    part.controllers.add(ctrl, o);
            });
        }
        return true;
    }

    // Throwing weapons have no sheath. One of them hangs on the belt with the point down, long ones like javelins are
    // carried on the back.
    bool Sheath::attachThrown(const MWWorld::ConstPtr& weapon)
    {
        auto node = mActor.context().readNode(weapon.getClass().getModel(weapon));
        const std::vector<vsg::vec3> points = BodyFit::points(*node);
        vsg::box box;
        for (const vsg::vec3& point : points)
            box.add(point);
        if (!box.valid() || !mBody.hasSkeleton())
            return false;
        const vsg::vec3 size = box.max - box.min;
        int length = 0, thickness = 0;
        for (int i = 1; i < 3; ++i)
        {
            if (size[i] > size[length])
                length = i;
            if (size[i] <= size[thickness])
                thickness = i;
        }
        if (length == thickness)
            return false;
        const int width = 3 - length - thickness;

        const bool onBack = size[length] > 45.f;
        const int type = onBack ? ESM::Weapon::SpearTwoWide : ESM::Weapon::MarksmanThrown;
        const std::string& boneName = MWMechanics::getWeaponType(type)->mSheathingBone;
        Anim::Bone* bone = mActor.animation->bones.search(boneName);
        if (!bone)
            return false;

        std::vector<Anim::Animation> animations;
        animations.push_back(MWAnim::cloneIfRequired(node));
        addEnv(node, weapon, getTransparency(mActor));

        BodyFit::Item item(node, getFit(true));
        if (!onBack)
        {
            const float unit = mBody.unit();
            const vsg::vec3& pelvis = mBody.pelvis();
            const vsg::mat4 boneMatrix = mBody.boneMatrix(bone->node());
            item.side = vsg::normalize(vsg::vec3(boneMatrix[3][0] - pelvis.x, boneMatrix[3][1] - pelvis.y, 0.f));

            vsg::vec3 axes[3];
            axes[length] = vsg::vec3(0.f, 0.f, isPointAtStart(points, box, length, width) ? 1.f : -1.f);
            axes[thickness] = item.side;
            axes[width] = vsg::cross(axes[(width + 1) % 3], axes[(width + 2) % 3]);
            const vsg::mat4 rotation(axes[0].x, axes[0].y, axes[0].z, 0.f, axes[1].x, axes[1].y, axes[1].z, 0.f,
                axes[2].x, axes[2].y, axes[2].z, 0.f, 0.f, 0.f, 0.f, 1.f);
            const vsg::vec3 top = pelvis + item.side * (14.f * unit) + vsg::vec3(0.f, 0.f, 8.f * unit);
            item.base = vsg::inverse_4x3(boneMatrix) * vsg::translate(top - vsg::vec3(0.f, 0.f, 0.5f * size[length]))
                * rotation * vsg::translate((box.min + box.max) * -0.5f);
        }
        auto shown = vsg::Switch::create();
        shown->children = { { vsg::MASK_OFF, item.transform } };
        mArrows = { shown };
        mWeapon.items.push_back(std::move(item));
        return attach(mWeapon, std::move(animations), boneName, shown);
    }

    // The models are shared, so nodes are replaced while a model gets copied and not afterwards
    bool Sheath::updateWeapon(const MWWorld::Ptr& ptr)
    {
        const bool changed = remove(mWeapon);
        mArrows.clear();
        if (!weaponSheathing() || !mActor.animation)
            return changed;

        const MWWorld::InventoryStore& inv = ptr.getClass().getInventoryStore(ptr);
        auto weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end() || weapon->getTypeName() != typeid(ESM::Weapon).name())
            return changed;

        const ESM::WeaponType* weaponType = getWeaponType(*weapon);
        const bool thrown = weaponType->mWeaponClass == ESM::WeaponType::Thrown;
        const bool melee = weaponType->mWeaponClass == ESM::WeaponType::Melee;
        static const bool showQuivers = Settings::Manager::getBool("show quivers", "Game");
        const bool showWeapon = !mActor.isShown(Wield::Weapon);
        const bool showSheath = melee || showQuivers;
        if (!thrown && !showWeapon && !showSheath)
            return changed;

        const std::string mesh = weapon->getClass().getModel(*weapon);
        const std::string& boneName = weaponType->mSheathingBone;
        // There is no such bone in first person
        if (mesh.empty() || boneName.empty() || !mActor.animation->bones.search(boneName))
            return changed;

        const MWAnim::Context& context = mActor.context();
        const float alpha = getTransparency(mActor);
        const std::string scabbard = sheathModel(mesh);
        const bool hasScabbard = exists(scabbard);
        std::vector<Anim::Animation> animations;
        try
        {
            if (thrown)
            {
                const bool attached = attachThrown(*weapon);
                updateQuiver(ptr);
                return attached || changed;
            }

            // If the scabbard is not found, use a weapon mesh as fallback
            if (!hasScabbard)
            {
                if (!showWeapon)
                    return changed;
                auto node = context.readNode(mesh);
                animations.push_back(MWAnim::cloneIfRequired(node));
                addEnv(node, *weapon, alpha);
                mWeapon.items.emplace_back(node, getFit());
                return attach(mWeapon, std::move(animations), boneName) || changed;
            }

            auto model = context.readNode(scabbard);
            const MWWorld::ConstPtr ammo = getAmmo(*weapon, inv);
            const std::vector<const vsg::Node*> weaponPath = findPath(*model, "Bip01 Weapon");

            // A bow and its quiver are two items, both of them have to lie on the back. So there is one copy with
            // the weapon and one with everything else.
            auto addItem = [&](bool withWeapon, bool withSheath) {
                const vsg::Node* weaponNode = weaponPath.empty() ? nullptr : weaponPath.back();
                bool insideWeapon = false;
                std::vector<const vsg::Node*> arrowNodes;

                Anim::CloneCallback find = [&](const vsg::Node& n) -> vsg::ref_ptr<vsg::Node> {
                    if (&n == weaponNode)
                    {
                        // When we draw weapon, hide the Weapon node from sheath model
                        if (!withWeapon)
                            return vsg::Node::create();
                        insideWeapon = true;
                    }
                    else if (!withSheath && !insideWeapon
                        && std::find(weaponPath.begin(), weaponPath.end(), &n) == weaponPath.end())
                        return vsg::Node::create();
                    // Only the first node with this name counts
                    else if (arrowNodes.empty() && isNamed(n, "Bip01 Ammo"))
                    {
                        if (auto group = dynamic_cast<const vsg::Group*>(&n))
                            arrowNodes.assign(group->children.begin(), group->children.end());
                        mArrows.resize(arrowNodes.size());
                    }
                    return {};
                };
                Anim::PostCloneCallback fill
                    = [&](const vsg::Node& original, const vsg::Node* clone) -> vsg::ref_ptr<vsg::Node> {
                    if (&original == weaponNode)
                        insideWeapon = false;
                    auto group = dynamic_cast<vsg::Group*>(const_cast<vsg::Node*>(clone));
                    if (!group)
                        return {};
                    if (&original == weaponNode)
                    {
                        // If mesh author declared empty weapon node, use transformation from this node, but use the
                        // common weapon mesh. This approach allows to tweak weapon position without need to store
                        // the whole weapon mesh in the _sh file.
                        if (group->children.empty())
                        {
                            auto fallback = context.readNode(mesh);
                            animations.push_back(MWAnim::cloneIfRequired(fallback));
                            group->addChild(fallback);
                        }
                        vsg::ref_ptr<vsg::Node> ret{ group };
                        addEnv(ret, *weapon, alpha);
                        return ret;
                    }
                    auto arrowNode = std::find(arrowNodes.begin(), arrowNodes.end(), &original);
                    if (arrowNode != arrowNodes.end() && !ammo.isEmpty())
                    {
                        auto arrow = context.readNode(ammo.getClass().getModel(ammo));
                        animations.push_back(MWAnim::cloneIfRequired(arrow));
                        addEnv(arrow, ammo, alpha);
                        auto shown = vsg::Switch::create();
                        shown->children = { { vsg::MASK_OFF, arrow } };
                        mArrows[arrowNode - arrowNodes.begin()] = shown;
                        group->children = { shown };
                    }
                    return {};
                };
                auto node = model;
                animations.push_back(Anim::cloneIfRequired(node, find, fill));
                mWeapon.items.emplace_back(node, getFit());
            };
            if (melee)
                addItem(showWeapon, true);
            else
            {
                if (showSheath)
                    addItem(false, true);
                if (showWeapon && !weaponPath.empty())
                    addItem(true, false);
            }
            auto group = vsg::Group::create();
            for (const BodyFit::Item& item : mWeapon.items)
                group->addChild(item.transform);
            const bool attached = attach(mWeapon, std::move(animations), boneName, group);
            updateQuiver(ptr);
            return attached || changed;
        }
        catch (std::exception& e)
        {
            Log(Debug::Error) << "Error: holstered weapon " << mesh << ": " << e.what();
            mArrows.clear();
            mWeapon.items.clear();
            return changed;
        }
    }

    void Sheath::updateQuiver(const MWWorld::Ptr& ptr)
    {
        if (mArrows.empty())
            return;
        const MWWorld::InventoryStore& inv = ptr.getClass().getInventoryStore(ptr);
        auto weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        int count = 0;
        if (weapon != inv.end() && weapon->getTypeName() == typeid(ESM::Weapon).name())
        {
            const MWWorld::ConstPtr ammo = getAmmo(*weapon, inv);
            if (!ammo.isEmpty())
            {
                count = ammo.getRefData().getCount();
                // One of them is in the hand or on the string
                const bool thrown = getWeaponType(*weapon)->mWeaponClass == ESM::WeaponType::Thrown;
                if (mActor.isShown(thrown ? Wield::Weapon : Wield::Ammo))
                    --count;
            }
        }
        bool changed = false;
        for (size_t i = 0; i < mArrows.size(); ++i)
        {
            const vsg::Mask mask = static_cast<int>(i) < count ? vsg::MASK_ALL : vsg::MASK_OFF;
            if (!mArrows[i] || mArrows[i]->children[0].mask == mask)
                continue;
            if (!changed)
                vsgUtil::beforeSceneChange("quiver");
            changed = true;
            mArrows[i]->children[0].mask = mask;
        }
    }

    bool Sheath::updateShield(const MWWorld::Ptr& ptr, const ESM::NPC* npc)
    {
        const bool changed = remove(mShield);
        if (!shieldSheathing() || !mActor.animation || mActor.isShown(Wield::CarriedLeft))
            return changed;

        const MWWorld::InventoryStore& inv = ptr.getClass().getInventoryStore(ptr);
        auto shield = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
        if (shield == inv.end() || shield->getTypeName() != typeid(ESM::Armor).name())
            return changed;

        // Can not show holstered shields with two-handed weapons at all
        auto weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end() || !isOneHanded(*weapon))
            return changed;

        static const std::string boneName = "Bip01 AttachShield";
        if (!mActor.animation->bones.search(boneName))
            return changed;

        const MWAnim::Context& context = mActor.context();
        std::string mesh;
        std::vector<Anim::Animation> animations;
        try
        {
            mesh = getSheathedShieldMesh(*shield, npc, context);
            if (mesh.empty())
                return changed;

            // If we have no dedicated sheath model, use basic shield model as fallback
            const std::string sheath = sheathModel(mesh);
            vsg::ref_ptr<vsg::Node> node;
            if (!exists(sheath))
            {
                node = context.readNode(mesh);
                animations.push_back(MWAnim::cloneIfRequired(node));
            }
            else
            {
                const vsg::Node* sheathNode = nullptr;
                Anim::CloneCallback find = [&](const vsg::Node& n) -> vsg::ref_ptr<vsg::Node> {
                    if (!sheathNode && isNamed(n, "Bip01 Sheath"))
                        sheathNode = &n;
                    return {};
                };
                Anim::PostCloneCallback fill
                    = [&](const vsg::Node& original, const vsg::Node* clone) -> vsg::ref_ptr<vsg::Node> {
                    // If mesh author declared an empty sheath node, use transformation from this node, but use the
                    // common shield mesh. This approach allows to tweak shield position without need to store the
                    // whole shield mesh in the _sh file.
                    auto group = dynamic_cast<vsg::Group*>(const_cast<vsg::Node*>(clone));
                    if (&original == sheathNode && group && group->children.empty())
                    {
                        auto fallback = context.readNode(mesh);
                        animations.push_back(MWAnim::cloneIfRequired(fallback));
                        group->addChild(fallback);
                    }
                    return {};
                };
                node = context.readNode(sheath);
                animations.push_back(Anim::cloneIfRequired(node, find, fill));
            }
            addEnv(node, *shield, getTransparency(mActor));
            mShield.items.emplace_back(node, getFit());
            mShield.items.back().handle = true;
            return attach(mShield, std::move(animations), boneName) || changed;
        }
        catch (std::exception& e)
        {
            Log(Debug::Error) << "Error: holstered shield " << mesh << ": " << e.what();
            mShield.items.clear();
            return changed;
        }
    }
}
