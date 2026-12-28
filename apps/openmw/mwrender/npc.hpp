#ifndef VSGOPENMW_MWRENDER_NPC_H
#define VSGOPENMW_MWRENDER_NPC_H

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <vsg/maths/vec4.h>

#include <components/animation/animation.hpp>
#include <components/animation/autoplay.hpp>
#include <components/animation/update.hpp>
#include <components/esm/refid.hpp>
#include <components/esm3/loadarmo.hpp>
#include <components/mwanimation/context.hpp>
#include <components/mwanimation/wielding.hpp>

#include "../mwworld/inventorystore.hpp"
#include "../mwworld/ptr.hpp"

#include "sheath.hpp"

namespace ESM
{
    class Light;
    class NPC;
}
namespace MWAnim
{
    class Face;
    class Context;
}
namespace MWRender
{

    class Npc : public MWAnim::Wielding, public MWWorld::InventoryStoreListener
    {
        MWWorld::Ptr mPtr;

    public:
        enum class ViewMode
        {
            Normal,
            FirstPerson,
            HeadOnly
        };
        // objectRoot gets the skeleton, see MWAnim::Object::skeletonParent
        Npc(const MWAnim::Context& mwctx, const MWWorld::Ptr& ptr, ViewMode viewMode = ViewMode::Normal,
            vsg::Group* objectRoot = nullptr);
        ~Npc();

        MWWorld::Ptr getPtr() { return mPtr; }

        void setFacialState(bool enable, bool talking, float loudness);

        void update(float dt) override;

        // Returns false if nothing has changed since the last call. A server sends the equipment of an actor item
        // by item, and rebuilding all parts every time takes long.
        bool updateParts();
        void updateEquipment() override;

        // Sounds and effects of items with constant effect enchantments
        void equipmentChanged() override;
        void permanentEffectAdded(const ESM::MagicEffect* magicEffect, bool isNew) override;

        /// Rebuilds the NPC, updating their root model, animation sources, and equipment.
        void rebuild();

        void compile();

        // Compiles the parts once per frame with compileDeferred() and not after every change of the equipment
        void setDeferCompile(bool defer) { mDeferCompile = defer; }
        // Has to be called before the frame is recorded
        static void compileDeferred();

        /// Get the inventory slot that the given node path leads into, or -1 if not found.
        int getSlot(const std::vector<const vsg::Node*>& path) const;

        void setVampire(bool vampire);

        void updateHolstered(Wield w) override;

        void updatePtr(const MWWorld::Ptr& updated);

        std::set<ESM::RefId> soundsToPlay;

    protected:
        std::vector<vsg::Node*> mParts[ESM::PRT_Count];
        const MWAnim::Context* mPartContext{};
        bool mDeferCompile = false;
        bool mCompileQueued = false;
        void compileNow();
        void updatePartsNow();
        std::string partsKey() const;
        std::string mPartsKey;
        uint64_t mPartChanges = 0; // counts added and removed parts
        uint64_t mPartChangesAtKey = ~uint64_t(0);

        const ESM::NPC* mNpc;
        std::string mHeadModel;
        std::string mHairModel;
        ViewMode mViewMode;

        enum class NpcType
        {
            Normal,
            Werewolf,
            Vampire
        } mNpcType;

        int mPartslots[ESM::PRT_Count]; // Each part slot is taken by clothing, armor, or is empty
        int mPartPriorities[ESM::PRT_Count];
        // Slots of the items that have a first person model, see the bare arms in updatePartsNow()
        std::set<int> mFirstPersonModelGroups;

        std::unique_ptr<MWAnim::Face> mFace;

        // updateParts() clears all controllers but only inserts the parts that have changed. The other parts need
        // their controllers back, otherwise their skins would freeze.
        struct PartController
        {
            Anim::Update* dst; // nullptr -- autoPlay
            const Anim::Controller* ctrl;
            vsg::Object* target;
            int offset;
        };
        std::vector<PartController> mPartControllers[ESM::PRT_Count];
        std::array<unsigned, ESM::PRT_Count> mPartGeneration{};
        void relinkSurvivingParts(const std::array<unsigned, ESM::PRT_Count>& generations);

        // A part that was removed in updateParts() waits here. If the same part gets inserted again, it doesn't
        // have to be loaded, copied and compiled once more.
        struct PartInfo
        {
            std::string model;
            std::string bonename;
            std::optional<vsg::vec4> glow;
            const ESM::Light* light = nullptr;
            float transparency = 1.f;
            bool sameAs(const PartInfo& other) const;
        };
        std::array<PartInfo, ESM::PRT_Count> mPartInfo; // the parts that are inserted now
        struct StashedPart
        {
            bool valid = false;
            std::vector<vsg::Node*> path;
            std::vector<PartController> controllers;
            unsigned generation = 0;
            PartInfo info;
        };
        std::array<StashedPart, ESM::PRT_Count> mStash;
        bool mStashing = false;
        void destroyPart(std::vector<vsg::Node*>& path);
        void flushStash();

        void updateNpcBase();

        NpcType getNpcType() const;

        void insertBoundedPart(ESM::PartReferenceType type, const std::string& model, const std::string& bonename,
            std::optional<vsg::vec4> glowColor, const ESM::Light* light);

        void removeIndividualPart(ESM::PartReferenceType type);
        void reserveIndividualPart(ESM::PartReferenceType type, int group, int priority);

        bool addOrReplaceIndividualPart(ESM::PartReferenceType type, int group, int priority, const std::string& mesh,
            std::optional<vsg::vec4> glowColor = {}, const ESM::Light* light = {});
        void removePartGroup(int group);
        void addPartGroup(int group, int priority, const std::vector<ESM::PartReference>& parts,
            std::optional<vsg::vec4> glowColor = {});
        void addWeapon();
        void addCarriedLeft();
        void addAmmo();
        void removeAmmo();
        std::vector<vsg::Node*> mAmmoPath;
        Sheath mSheath{ *this };

        static NpcType getNpcType(const MWWorld::Ptr& ptr);
        void clearControllers();
    };

}

#endif
