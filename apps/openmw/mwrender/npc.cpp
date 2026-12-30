#include "npc.hpp"

#include <algorithm>
#include <sstream>
#include <typeinfo>
#include <vector>

#include <vsg/core/Objects.h>
#include <vsg/nodes/StateGroup.h>

#include <components/animation/clone.hpp>
#include <components/animation/context.hpp>
#include <components/animation/controllermap.hpp>
#include <components/animation/transform.hpp>
#include <components/debug/debuglog.hpp>
#include <components/esm/refid.hpp>
#include <components/esm3/loadmgef.hpp>
#include <components/esm3/loadrace.hpp>
#include <components/misc/resourcehelpers.hpp>
#include <components/misc/stringops.hpp>
#include <components/mwanimation/attach.hpp>
#include <components/mwanimation/bones.hpp>
#include <components/mwanimation/clone.hpp>
#include <components/mwanimation/decorate.hpp>
#include <components/mwanimation/face.hpp>
#include <components/mwanimation/groups.hpp>
#include <components/mwanimation/partbones.hpp>
#include <components/mwanimation/rootbound.hpp>
#include <components/pipeline/bindings.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/settings/settings.hpp>
#include <components/vfs/manager.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/name.hpp>
#include <components/vsgutil/readnode.hpp>
#include <components/vsgutil/removechild.hpp>
#include <components/vsgutil/scenechange.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/mechanicsmanager.hpp"
#include "../mwbase/soundmanager.hpp"
#include "../mwbase/world.hpp"

#include "../mwmechanics/actorutil.hpp"
#include "../mwmechanics/npcstats.hpp"
#include "../mwmechanics/weapontype.hpp"

#include "../mwworld/class.hpp"
#include "../mwworld/esmstore.hpp"
#include "../mwworld/inventorystore.hpp"

#include "bodyparts.hpp"
#include "custombones.hpp"
#include "effect.hpp"
#include "env.hpp"
#include "sheath.hpp"
#include "transparency.hpp"

namespace
{
    // Actors that wait for Npc::compileDeferred
    std::vector<MWRender::Npc*> sDeferredCompile;
}

namespace MWRender
{
    Npc::Npc(const MWAnim::Context& mwctx, const MWWorld::Ptr& ptr, ViewMode viewMode, vsg::Group* objectRoot)
        : Wielding(mwctx)
        , mPtr(ptr)
        , mViewMode(viewMode)
        , mNpcType(getNpcType(ptr))
    {
        mPartContext = &mContext;
        mNpc = mPtr.get<ESM::NPC>()->mBase;

        mFace = std::make_unique<MWAnim::Face>();

        for (size_t i = 0; i < ESM::PRT_Count; i++)
        {
            mPartslots[i] = -1; // each slot is empty
            mPartPriorities[i] = 0;
        }

        if (objectRoot)
            setObjectRoot(objectRoot);
        updateNpcBase();
    }

    Npc::~Npc()
    {
        if (mCompileQueued)
            sDeferredCompile.erase(
                std::remove(sDeferredCompile.begin(), sDeferredCompile.end(), this), sDeferredCompile.end());
    }

    Npc::NpcType Npc::getNpcType() const
    {
        const MWWorld::Class& cls = mPtr.getClass();
        // Dead vampires should typically stay vampires.
        if (mNpcType == NpcType::Vampire && cls.getNpcStats(mPtr).isDead() && !cls.getNpcStats(mPtr).isWerewolf())
            return mNpcType;
        return getNpcType(mPtr);
    }

    Npc::NpcType Npc::getNpcType(const MWWorld::Ptr& ptr)
    {
        const MWWorld::Class& cls = ptr.getClass();
        Npc::NpcType curType = NpcType::Normal;
        if (cls.getCreatureStats(ptr).getMagicEffects().get(ESM::MagicEffect::Vampirism).getMagnitude() > 0)
            curType = NpcType::Vampire;
        if (cls.getNpcStats(ptr).isWerewolf())
            curType = NpcType::Werewolf;
        return curType;
    }

    void Npc::compile()
    {
        // A new actor is compiled together with its parts in Scene::compilePending
        if (MWAnim::rootPendingCompile(*node()))
        {
            if (getTransparency(*this) < 1.f)
                ensureTransparentPipelines(*this);
            return;
        }
        // The root isn't recorded until compileDeferred() is done, so an unfinished part never gets into a frame
        if (mDeferCompile)
        {
            MWAnim::setRootPendingCompile(*node());
            if (!mCompileQueued)
            {
                mCompileQueued = true;
                sDeferredCompile.push_back(this);
            }
            return;
        }
        compileNow();
    }

    void Npc::compileNow()
    {
        if (!mPartContext->compileContext->compile(node()))
        {
            clearControllers();
            for (size_t i = 0; i < ESM::PRT_Count; ++i)
                removeIndividualPart(static_cast<ESM::PartReferenceType>(i));
            removeAmmo();
            mSheath.clear();
        }
        else if (getTransparency(*this) < 1.f)
            ensureTransparentPipelines(*this);
    }

    void Npc::compileDeferred()
    {
        if (sDeferredCompile.empty())
            return;
        std::vector<Npc*> npcs;
        npcs.swap(sDeferredCompile);
        const uint64_t recordFrame = Anim::sRecordFrame.load(std::memory_order_relaxed);
        const vsgUtil::CompileContext* compileContext = npcs.front()->mPartContext->compileContext.get();
        auto batch = vsg::Objects::create();
        std::vector<Npc*> batched;
        for (Npc* npc : npcs)
        {
            npc->mCompileQueued = false;
            if (npc->mPartContext->compileContext.get() == compileContext)
            {
                batch->children.emplace_back(npc->node());
                batched.push_back(npc);
            }
            else
            {
                npc->compileNow(); // can't share the batch
                MWAnim::setRootCompiled(*npc->node(), recordFrame);
            }
        }
        if (batched.empty())
            return;
        if (compileContext->compile(batch))
        {
            for (Npc* npc : batched)
            {
                MWAnim::setRootCompiled(*npc->node(), recordFrame);
                if (getTransparency(*npc) < 1.f)
                    ensureTransparentPipelines(*npc);
            }
            return;
        }
        // Compile them one by one, the ones that fail lose their parts
        for (Npc* npc : batched)
        {
            npc->compileNow();
            MWAnim::setRootCompiled(*npc->node(), recordFrame);
        }
    }

    void Npc::rebuild()
    {
        updateNpcBase();
        compile();

        MWBase::Environment::get().getMechanicsManager()->forceStateUpdate(mPtr);
    }

    int Npc::getSlot(const std::vector<const vsg::Node*>& path) const
    {
        for (int i = 0; i < ESM::PRT_Count; ++i)
        {
            const auto& comparePath = mParts[i];
            if (comparePath.empty())
                continue;
            auto i1 = comparePath.begin();
            auto i2 = path.begin();
            while (i2 != path.end() && i1 != comparePath.end())
            {
                if (*i1 == *i2)
                    ++i1;
                ++i2;
            }
            if (i1 == comparePath.end())
                return mPartslots[i];
        }
        return -1;
    }

    void Npc::updateNpcBase()
    {
        for (size_t i = 0; i < ESM::PRT_Count; i++)
            removeIndividualPart((ESM::PartReferenceType)i);
        // They are attached to the old bones
        removeAmmo();
        mSheath.clear();

        const MWWorld::ESMStore& store = MWBase::Environment::get().getWorld()->getStore();
        const ESM::Race* race = store.get<ESM::Race>().find(mNpc->mRace);
        NpcType curType = getNpcType();
        bool isWerewolf = (curType == NpcType::Werewolf);
        bool isVampire = (curType == NpcType::Vampire);
        bool isFemale = !mNpc->isMale();

        auto& bodyPartStore = store.get<ESM::BodyPart>();
        mHeadModel = getHeadModel(isWerewolf, isVampire, isFemale, mNpc->mRace, mNpc->mHead, bodyPartStore);
        mHairModel = getHairModel(isWerewolf, mNpc->mHair, bodyPartStore);

        bool is1stPerson = mViewMode == ViewMode::FirstPerson;
        bool isBeast = (race->mData.mFlags & ESM::Race::Beast) != 0;

        std::string defaultSkeleton = mContext.pickSkeleton(is1stPerson, isFemale, isBeast, isWerewolf);

        std::string smodel = defaultSkeleton;
        if (!is1stPerson && !isWerewolf && !mNpc->mModel.empty())
            smodel = mNpc->mModel;

        std::vector<std::string> sources;
        if (!is1stPerson)
        {
            const auto& base = mContext.files.xbaseanim;
            if (smodel != base && !isWerewolf)
                sources.emplace_back(base);

            if (smodel != defaultSkeleton && base != defaultSkeleton)
                sources.emplace_back(defaultSkeleton);

            sources.emplace_back(smodel);

            if (!isWerewolf && Misc::StringUtils::lowerCase(mNpc->mRace).find("argonian") != std::string::npos)
                sources.emplace_back(mContext.xargonianswimkna);
        }
        else
        {
            const auto& base = mContext.firstPersonFiles.xbaseanim;
            if (smodel != base && !isWerewolf)
                sources.emplace_back(base);
            sources.emplace_back(smodel);
        }

        vsg::ref_ptr<vsg::Node> node = mContext.readActor(smodel);
        if (useCustomBones())
            node = withCustomBones(node, smodel, { defaultSkeleton, smodel }, mContext);

        // The character controller has a pointer to the animation, so reset it instead of creating a new one. The
        // controllers of the parts point to the old bones and have to go first.
        clearControllers();
        auto newBones = MWAnim::Bones(static_cast<const vsg::Node&>(*node), MWAnim::groups);
        if (animation)
            animation->reset(newBones, MWAnim::sNumBlendMasks);
        else
            animation = std::make_unique<MWAnim::Play>(newBones, MWAnim::sNumBlendMasks);
        mSheath.setSkeleton();
        animation->addAnimSources(mContext.readAnimations(sources), smodel);
        assignBones();
        updateParts();
    }

    void Npc::updateEquipment()
    {
        if (updateParts())
            compile();
    }

    void Npc::relinkSurvivingParts(const std::array<unsigned, ESM::PRT_Count>& generations)
    {
        for (size_t i = 0; i < ESM::PRT_Count; ++i)
        {
            if (mParts[i].empty() || mPartGeneration[i] != generations[i])
                continue;
            for (const auto& pc : mPartControllers[i])
            {
                if (pc.dst)
                    pc.dst->add(pc.ctrl, pc.target);
                else
                    autoPlay.add(pc.ctrl, pc.target, pc.offset);
            }
        }
    }

    void Npc::clearControllers()
    {
        autoPlay.clear();
        mStaticControllers.clear();
        mFace->clear();
        mWeaponControllers.clear();
    }

    namespace
    {
        // The models only depend on the record of the item, not on the item itself
        const void* itemRecord(const MWWorld::ConstPtr& item)
        {
            const std::string& type = item.getTypeName();
            if (type == typeid(ESM::Clothing).name())
                return item.get<ESM::Clothing>()->mBase;
            if (type == typeid(ESM::Armor).name())
                return item.get<ESM::Armor>()->mBase;
            if (type == typeid(ESM::Weapon).name())
                return item.get<ESM::Weapon>()->mBase;
            if (type == typeid(ESM::Light).name())
                return item.get<ESM::Light>()->mBase;
            return item.getBase();
        }
    }

    // Everything the parts depend on
    std::string Npc::partsKey() const
    {
        std::ostringstream key;
        key << static_cast<int>(getNpcType()) << '|' << static_cast<int>(mViewMode) << '|' << mNpc << '|' << mHeadModel
            << '|' << mHairModel;
        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        for (int slot = 0; slot < MWWorld::InventoryStore::Slots; ++slot)
        {
            auto item = inv.getSlot(slot);
            key << '|';
            if (item == inv.end())
            {
                key << '-';
                continue;
            }
            key << item->getTypeName() << '@' << itemRecord(*item);
            if (auto glow = getGlowColor(*item))
                key << '*' << (*glow)[0] << ',' << (*glow)[1] << ',' << (*glow)[2] << ',' << (*glow)[3];
        }
        return key.str();
    }

    bool Npc::updateParts()
    {
        if (mDeferCompile && mPartChanges == mPartChangesAtKey && partsKey() == mPartsKey)
            return false;
        updatePartsNow();
        mPartsKey = partsKey();
        mPartChangesAtKey = mPartChanges;
        return true;
    }

    void Npc::updatePartsNow()
    {
        NpcType curType = getNpcType();
        if (curType != mNpcType)
        {
            mNpcType = curType;
            rebuild();
            return;
        }

        clearControllers();
        soundsToPlay.clear();
        mSheath.body().clearBody();

        struct RelinkOnExit
        {
            Npc& npc;
            const std::array<unsigned, ESM::PRT_Count> generations;
            ~RelinkOnExit() { npc.relinkSurvivingParts(generations); }
        } relinkOnExit{ *this, mPartGeneration };
        // Declared after relinkOnExit, because it has to run first
        mStashing = mDeferCompile;
        struct FlushStashOnExit
        {
            Npc& npc;
            ~FlushStashOnExit() { npc.flushStash(); }
        } flushStashOnExit{ *this };

        static const struct
        {
            int slot;
            int basePriority;
        } slotlist[] = { // FIXME: Priority is based on the number of reserved slots. There should be a better way.
            { MWWorld::InventoryStore::Slot_Robe, 11 }, { MWWorld::InventoryStore::Slot_Skirt, 3 },
            { MWWorld::InventoryStore::Slot_Helmet, 0 }, { MWWorld::InventoryStore::Slot_Cuirass, 0 },
            { MWWorld::InventoryStore::Slot_Greaves, 0 }, { MWWorld::InventoryStore::Slot_LeftPauldron, 0 },
            { MWWorld::InventoryStore::Slot_RightPauldron, 0 }, { MWWorld::InventoryStore::Slot_Boots, 0 },
            { MWWorld::InventoryStore::Slot_LeftGauntlet, 0 }, { MWWorld::InventoryStore::Slot_RightGauntlet, 0 },
            { MWWorld::InventoryStore::Slot_Shirt, 0 }, { MWWorld::InventoryStore::Slot_Pants, 0 },
            { MWWorld::InventoryStore::Slot_CarriedLeft, 0 }, { MWWorld::InventoryStore::Slot_CarriedRight, 0 }
        };
        static const size_t slotlistsize = sizeof(slotlist) / sizeof(slotlist[0]);

        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        mFirstPersonModelGroups.clear();
        for (size_t i = 0; i < slotlistsize && mViewMode != ViewMode::HeadOnly; i++)
        {
            auto store = inv.getSlot(slotlist[i].slot);

            removePartGroup(slotlist[i].slot);

            if (store == inv.end())
                continue;

            if (slotlist[i].slot == MWWorld::InventoryStore::Slot_Helmet)
                removeIndividualPart(ESM::PRT_Hair);

            int prio = 1;
            auto glowColor = getGlowColor(*store);
            if (store->getTypeName() == typeid(ESM::Clothing).name())
            {
                prio = ((slotlist[i].basePriority + 1) << 1) + 0;
                const ESM::Clothing* clothes = store->get<ESM::Clothing>()->mBase;
                addPartGroup(slotlist[i].slot, prio, clothes->mParts.mParts, glowColor);
            }
            else if (store->getTypeName() == typeid(ESM::Armor).name())
            {
                prio = ((slotlist[i].basePriority + 1) << 1) + 1;
                const ESM::Armor* armor = store->get<ESM::Armor>()->mBase;
                addPartGroup(slotlist[i].slot, prio, armor->mParts.mParts, glowColor);
            }

            if (slotlist[i].slot == MWWorld::InventoryStore::Slot_Robe)
            {
                ESM::PartReferenceType parts[] = { ESM::PRT_Groin, ESM::PRT_Skirt, ESM::PRT_RLeg, ESM::PRT_LLeg,
                    ESM::PRT_RUpperarm, ESM::PRT_LUpperarm, ESM::PRT_RKnee, ESM::PRT_LKnee, ESM::PRT_RForearm,
                    ESM::PRT_LForearm, ESM::PRT_Cuirass };
                size_t parts_size = sizeof(parts) / sizeof(parts[0]);
                for (size_t p = 0; p < parts_size; ++p)
                    reserveIndividualPart(parts[p], slotlist[i].slot, prio);
            }
            else if (slotlist[i].slot == MWWorld::InventoryStore::Slot_Skirt)
            {
                reserveIndividualPart(ESM::PRT_Groin, slotlist[i].slot, prio);
                reserveIndividualPart(ESM::PRT_RLeg, slotlist[i].slot, prio);
                reserveIndividualPart(ESM::PRT_LLeg, slotlist[i].slot, prio);
            }
        }

        if (mViewMode != ViewMode::FirstPerson)
        {
            if (mPartPriorities[ESM::PRT_Head] < 1 && !mHeadModel.empty())
                addOrReplaceIndividualPart(ESM::PRT_Head, -1, 1, mHeadModel);
            if (mPartPriorities[ESM::PRT_Hair] < 1 && mPartPriorities[ESM::PRT_Head] <= 1 && !mHairModel.empty())
                addOrReplaceIndividualPart(ESM::PRT_Hair, -1, 1, mHairModel);
        }
        if (mViewMode == ViewMode::HeadOnly)
            return;

        addWeapon();
        addCarriedLeft();
        addAmmo();

        bool isWerewolf = (getNpcType() == NpcType::Werewolf);
        ESM::RefId race = isWerewolf ? ESM::RefId::stringRefId("werewolf") : mNpc->mRace;

        const std::vector<const ESM::BodyPart*>& parts
            = getBodyParts(race, !mNpc->isMale(), mViewMode == ViewMode::FirstPerson, isWerewolf,
                MWBase::Environment::get().getWorld()->getStore().get<ESM::BodyPart>());
        for (int part = ESM::PRT_Neck; part < ESM::PRT_Count; ++part)
        {
            if (mPartPriorities[part] < 1)
            {
                const ESM::BodyPart* bodypart = parts[part];
                if (bodypart)
                    addOrReplaceIndividualPart((ESM::PartReferenceType)part, -1, 1, bodypart->mModel);
            }
        }

        // Some robes and tops have no first person model, and the hands would float in the air. Show the bare arms
        // in this case. The slot still belongs to the item, so the arms disappear together with it. Gauntlets and
        // bracers may have missing parts on purpose, leave them alone.
        if (mViewMode == ViewMode::FirstPerson)
        {
            for (ESM::PartReferenceType part : { ESM::PRT_RWrist, ESM::PRT_LWrist, ESM::PRT_RForearm,
                     ESM::PRT_LForearm, ESM::PRT_RUpperarm, ESM::PRT_LUpperarm })
            {
                const int group = mPartslots[part];
                if (mPartPriorities[part] < 1 || !mParts[part].empty() || !parts[part]
                    || group == MWWorld::InventoryStore::Slot_LeftGauntlet
                    || group == MWWorld::InventoryStore::Slot_RightGauntlet || mFirstPersonModelGroups.count(group))
                    continue;
                insertBoundedPart(part, parts[part]->mModel, MWAnim::sPartBones.at(part), {}, nullptr);
            }
        }

        if (mSheath.body().hasSkeleton())
        {
            for (ESM::PartReferenceType part :
                { ESM::PRT_Cuirass, ESM::PRT_Groin, ESM::PRT_Skirt, ESM::PRT_RLeg, ESM::PRT_LLeg })
                if (!mParts[part].empty())
                    mSheath.body().addPart(vsg::ref_ptr{ mParts[part].back() }, mParts[part]);
            mSheath.place();
        }
    }

    void Npc::insertBoundedPart(ESM::PartReferenceType type, const std::string& model, const std::string& bonename,
        std::optional<vsg::vec4> glowColor, const ESM::Light* light)
    {
        ++mPartChanges;
        // The same part was removed in this update, so just put it back
        PartInfo info{ model, bonename, glowColor, light, getTransparency(*this) };
        if (mStash[type].valid)
        {
            auto& stash = mStash[type];
            stash.valid = false;
            if (stash.info.sameAs(info))
            {
                mParts[type] = std::move(stash.path);
                stash.path.clear();
                mPartControllers[type] = std::move(stash.controllers);
                stash.controllers.clear();
                mPartGeneration[type] = stash.generation; // relinkSurvivingParts() will return the controllers
                mPartInfo[type] = std::move(info);
                return;
            }
            stash.controllers.clear();
            destroyPart(stash.path);
        }
        auto node = mPartContext->readPart(model, type);
        bool mirror = bonename.find("Left") != std::string::npos;
        auto result = MWAnim::decorate(node, light, mirror);
        addEnv(node, glowColor, getTransparency(*this));
        if (result.light)
            result.light->fade = getTransparency(*this);
        if (type == ESM::PRT_Weapon)
        {
            mAttachAmmo = result.placeholders.attachAmmo;
            addSwitch(node, Wield::Weapon);
        }
        else if (type == ESM::PRT_Shield)
            addSwitch(node, Wield::CarriedLeft);

        auto path = MWAnim::attachBonesAndNode(node, *skeletonParent(), animation->bones, bonename);
        if (path.empty())
            return;

        Anim::Context ctx{ { transform() }, path, &animation->bones, &mPartContext->mask };
        Anim::Update* dst = &mStaticControllers;
        if (type == ESM::PRT_Head)
        {
            mFace->loadTags(*node);
            dst = &*mFace;
        }
        else if (type == ESM::PRT_Weapon)
            dst = &mWeaponControllers;

        auto offset = autoPlay.maxPhaseGroup();
        mPartControllers[type].clear();
        ++mPartGeneration[type];
        result.link(ctx, [this, dst, type, offset](const Anim::Controller* ctrl, vsg::Object* o) {
            // Also on a head, or the smoke of a mask would only move while the face does
            if (ctrl->hints.autoPlay)
            {
                autoPlay.add(ctrl, o, offset);
                mPartControllers[type].push_back({ nullptr, ctrl, o, offset });
            }
            else
            {
                dst->add(ctrl, o);
                mPartControllers[type].push_back({ dst, ctrl, o, offset });
            }
        });
        mParts[type] = path;
        mPartInfo[type] = std::move(info);
    }

    void Npc::update(float dt)
    {
        mFace->update(dt);
        Wielding::update(dt);
        mSheath.update(dt);
    }

    void Npc::removeIndividualPart(ESM::PartReferenceType type)
    {
        ++mPartChanges;
        mPartPriorities[type] = 0;
        mPartslots[type] = -1;
        if (type == ESM::PRT_Weapon)
            mAttachAmmo = nullptr;

        auto& path = mParts[type];
        // Keep it for now, the same part may come back
        if (mStashing && !path.empty() && !mStash[type].valid && type != ESM::PRT_Weapon && type != ESM::PRT_Shield
            && type != ESM::PRT_Head)
        {
            auto& stash = mStash[type];
            stash.valid = true;
            stash.path = std::move(path);
            path.clear();
            stash.controllers = std::move(mPartControllers[type]);
            mPartControllers[type].clear();
            stash.generation = mPartGeneration[type];
            stash.info = mPartInfo[type];
            return;
        }
        mPartControllers[type].clear();
        if (!path.empty())
            destroyPart(path);
    }

    void Npc::destroyPart(std::vector<vsg::Node*>& path)
    {
        if (!MWAnim::rootOutsideRecord(*node()))
            vsgUtil::beforeSceneChange("part removed");
        mPartContext->compileContext->detach(vsg::ref_ptr{path.back()});
        vsgUtil::prune<vsg::Group>(path, skeletonParent());
        path.clear();
    }

    void Npc::flushStash()
    {
        mStashing = false;
        for (auto& stash : mStash)
        {
            if (!stash.valid)
                continue;
            stash.valid = false;
            stash.controllers.clear();
            destroyPart(stash.path);
        }
    }

    bool Npc::PartInfo::sameAs(const PartInfo& other) const
    {
        if (model != other.model || bonename != other.bonename || light != other.light
            || transparency != other.transparency || glow.has_value() != other.glow.has_value())
            return false;
        if (glow)
            for (int i = 0; i < 4; ++i)
                if ((*glow)[i] != (*other.glow)[i])
                    return false;
        return true;
    }

    void Npc::reserveIndividualPart(ESM::PartReferenceType type, int group, int priority)
    {
        if (priority > mPartPriorities[type])
        {
            removeIndividualPart(type);
            mPartPriorities[type] = priority;
            mPartslots[type] = group;
        }
    }

    void Npc::removePartGroup(int group)
    {
        for (int i = 0; i < ESM::PRT_Count; i++)
        {
            if (mPartslots[i] == group)
                removeIndividualPart((ESM::PartReferenceType)i);
        }
    }

    bool Npc::addOrReplaceIndividualPart(ESM::PartReferenceType type, int group, int priority, const std::string& mesh,
        std::optional<vsg::vec4> glowColor, const ESM::Light* light)
    {
        if (priority <= mPartPriorities[type])
            return false;

        removeIndividualPart(type);
        mPartslots[type] = group;
        mPartPriorities[type] = priority;
        vsg::ref_ptr<vsg::Node> animGroup;
        std::string bonename = MWAnim::sPartBones.at(type);
        if (type == ESM::PRT_Weapon)
        {
            const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
            auto weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
            if (weapon != inv.end() && weapon->getTypeName() == typeid(ESM::Weapon).name())
            {
                int weaponType = weapon->get<ESM::Weapon>()->mBase->mData.mType;
                const std::string weaponBonename = MWMechanics::getWeaponType(weaponType)->mAttachBone;

                if (weaponBonename != bonename && animation->bones.search(weaponBonename))
                    bonename = weaponBonename;
            }
        }

        insertBoundedPart(type, mesh, bonename, glowColor, light);

        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        auto csi = inv.getSlot(group < 0 ? MWWorld::InventoryStore::Slot_Helmet : group);
        if (csi != inv.end())
        {
            const auto soundId = csi->getClass().getSound(*csi);
            if (!soundId.empty())
                soundsToPlay.emplace(soundId);
        }
        return true;
    }

    void Npc::addPartGroup(
        int group, int priority, const std::vector<ESM::PartReference>& parts, std::optional<vsg::vec4> glowColor)
    {
        bool firstPerson = (mViewMode == ViewMode::FirstPerson);
        bool female = !mNpc->isMale();
        auto& bodyPartStore = MWBase::Environment::get().getWorld()->getStore().get<ESM::BodyPart>();
        for (const ESM::PartReference& part : parts)
        {
            if (auto bodypart = getBodyPart(firstPerson, female, part, bodyPartStore))
            {
                const bool added = addOrReplaceIndividualPart(
                    (ESM::PartReferenceType)part.mPart, group, priority, bodypart->mModel, glowColor);
                const std::string& id = bodypart->mId;
                if (added && firstPerson && id.size() > 4
                    && Misc::StringUtils::ciEqual(id.substr(id.size() - 4), ".1st"))
                    mFirstPersonModelGroups.insert(group);
            }
            else
                reserveIndividualPart((ESM::PartReferenceType)part.mPart, group, priority);
        }
    }

    void Npc::addWeapon()
    {
        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        auto weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon != inv.end())
        {
            std::string mesh = weapon->getClass().getModel(*weapon);
            addOrReplaceIndividualPart(
                ESM::PRT_Weapon, MWWorld::InventoryStore::Slot_CarriedRight, 1, mesh, getGlowColor(*weapon));
        }
        else
            removeIndividualPart(ESM::PRT_Weapon);
        mSheath.updateWeapon(mPtr);
    }

    void Npc::addCarriedLeft()
    {
        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        auto iter = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
        if (iter != inv.end())
        {
            std::string mesh = iter->getClass().getModel(*iter);
            // For shields we must try to use the body part model
            if (iter->getTypeName() == typeid(ESM::Armor).name())
                mesh = getShieldMesh(*iter, mNpc);
            const ESM::Light* light{};
            if (iter->getTypeName() == typeid(ESM::Light).name())
                light = iter->get<ESM::Light>()->mBase;
            if (mesh.empty())
                reserveIndividualPart(ESM::PRT_Shield, MWWorld::InventoryStore::Slot_CarriedLeft, 1);
            else
                addOrReplaceIndividualPart(
                    ESM::PRT_Shield, MWWorld::InventoryStore::Slot_CarriedLeft, 1, mesh, getGlowColor(*iter), light);
        }
        else
            removeIndividualPart(ESM::PRT_Shield);

        mSheath.updateShield(mPtr, mNpc);
    }

    void Npc::addAmmo()
    {
        removeAmmo();
        // The arrow is hidden until the bow is drawn
        show(Wield::Ammo, false);
        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        auto ammo = inv.getSlot(MWWorld::InventoryStore::Slot_Ammunition);
        if (ammo != inv.end() && !mParts[ESM::PRT_Weapon].empty())
        {
            auto node = mPartContext->readNode(ammo->getClass().getModel(*ammo));
            auto result = MWAnim::cloneIfRequired(node);
            addEnv(node, getGlowColor(*ammo), getTransparency(*this));
            mAmmoPath = attachAmmo(node, result, getAmmoBone(inv));
            show(Wield::Ammo, isShown(Wield::Weapon) && isLoadedCrossbow(inv));
        }
        mSheath.updateQuiver(mPtr);
    }

    void Npc::removeAmmo()
    {
        if (!mAmmoPath.empty())
            destroyPart(mAmmoPath);
    }

    void Npc::updateHolstered(Wield w)
    {
        if (mViewMode == ViewMode::HeadOnly)
            return;
        bool changed = false;
        if (w == Wield::Weapon)
            changed = mSheath.updateWeapon(mPtr);
        else if (w == Wield::CarriedLeft)
            changed = mSheath.updateShield(mPtr, mNpc);
        else
            mSheath.updateQuiver(mPtr);
        if (changed)
            compile();
    }

    void Npc::setFacialState(bool enable, bool talking, float loudness)
    {
        mFace->enabled = enable;
        mFace->talking = talking;
        mFace->loudness = loudness;
    }

    void Npc::setVampire(bool vampire)
    {
        if (mNpcType == NpcType::Werewolf) // we can't have werewolf vampires, can we
            return;
        if ((mNpcType == NpcType::Vampire) != vampire)
        {
            if (mPtr == MWMechanics::getPlayer())
                MWBase::Environment::get().getWorld()->reattachPlayerCamera();
            else
                rebuild();
        }
    }

    void Npc::updatePtr(const MWWorld::Ptr& updated)
    {
        mPtr = updated;
    }

    void Npc::equipmentChanged()
    {
        bool changed = false;
        if (shieldSheathing())
        {
            int weaponType = ESM::Weapon::None;
            MWMechanics::getActiveWeapon(mPtr, &weaponType);
            const bool visible = isCarriedLeftVisible(mPtr, *this, weaponType);
            if (isShown(Wield::CarriedLeft) != visible)
            {
                show(Wield::CarriedLeft, visible);
                changed = mSheath.updateShield(mPtr, mNpc);
            }
        }
        if (updateParts() || changed)
            compile();
    }

    void Npc::permanentEffectAdded(const ESM::MagicEffect* magicEffect, bool isNew)
    {
        // During first auto equip, we don't play any sounds.
        // Basically we don't want sounds when the actor is first loaded,
        // the items should appear as if they'd always been equipped.
        if (isNew)
        {
            static const std::string schools[] = {
                "alteration", "conjuration", "destruction", "illusion", "mysticism", "restoration"
            };

            MWBase::SoundManager* sndMgr = MWBase::Environment::get().getSoundManager();
            if (!magicEffect->mHitSound.empty())
                sndMgr->playSound3D(mPtr, magicEffect->mHitSound, 1.0f, 1.0f);
            else
                sndMgr->playSound3D(mPtr, schools[magicEffect->mData.mSchool] + " hit", 1.0f, 1.0f);
        }

        if (!magicEffect->mHit.empty())
        {
            const ESM::Static* castStatic
                = MWBase::Environment::get().getWorld()->getStore().get<ESM::Static>().find(magicEffect->mHit);
            bool loop = (magicEffect->mData.mFlags & ESM::MagicEffect::ContinuousVfx) != 0;
            // Don't play particle VFX unless the effect is new or it should be looping.
            if (isNew || loop)
                MWRender::addEffect(mPtr, "meshes\\" + castStatic->mModel, magicEffect->mIndex, loop, "",
                    magicEffect->mParticle);
        }
    }
}
