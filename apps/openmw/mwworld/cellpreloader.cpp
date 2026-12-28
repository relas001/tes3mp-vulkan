#include "cellpreloader.hpp"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <optional>
#include <set>
#include <thread>
#include <typeinfo>
#include <unordered_set>
#include <utility>

#include <vsg/core/Objects.h>
#include <vsg/threading/OperationThreads.h>

#include <components/animation/controllermap.hpp>
#include <components/debug/debuglog.hpp>
#include <components/esm/loadcell.hpp>
#include <components/esm/loadclot.hpp>
#include <components/esm3/loadarmo.hpp>
#include <components/esm3/loadmgef.hpp>
#include <components/esm3/loadnpc.hpp>
#include <components/misc/resourcehelpers.hpp>
#include <components/mwanimation/context.hpp>
#include <components/resource/bulletshapemanager.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/vsgutil/compilecontext.hpp>
#include <components/vsgutil/compileop.hpp>
#include <components/vsgutil/operation.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"
#include "../mwmechanics/creaturestats.hpp"
#include "../mwmechanics/npcstats.hpp"
#include "../mwrender/bodyparts.hpp"
#include "../mwrender/landmanager.hpp"
#include "../mwrender/sheath.hpp"

#include "cellstore.hpp"
#include "class.hpp"
#include "esmstore.hpp"
#include "inventorystore.hpp"

namespace MWWorld
{
    namespace
    {
        struct Model
        {
            enum Type
            {
                Object,
                Animated,
                Part,
                Sheathed
            };
            Type type;
            std::string path;
            size_t part = 0; // which part of the body
        };

        // Body parts have a cache of their own (see MWAnim::Context::readPart), so collect them the same way
        // MWRender::Npc does. Otherwise every NPC would be parsed again on the main thread.
        void collectNpcParts(const MWWorld::Ptr& ptr, std::vector<Model>& models)
        {
            const MWWorld::LiveCellRef<ESM::NPC>* npc = ptr.get<ESM::NPC>();
            const MWWorld::ESMStore& store = MWBase::Environment::get().getWorld()->getStore();
            const auto& bodyPartStore = store.get<ESM::BodyPart>();
            const MWWorld::Class& cls = ptr.getClass();
            const bool werewolf = cls.getNpcStats(ptr).isWerewolf();
            const bool vampire
                = cls.getCreatureStats(ptr).getMagicEffects().get(ESM::MagicEffect::Vampirism).getMagnitude() > 0;
            const bool female = !npc->mBase->isMale();
            auto add = [&models](const std::string& path, size_t part, Model::Type type = Model::Part) {
                if (!path.empty())
                    models.push_back({ type, path, part });
            };
            add(MWRender::getHeadModel(werewolf, vampire, female, npc->mBase->mRace, npc->mBase->mHead, bodyPartStore),
                ESM::PRT_Head);
            add(MWRender::getHairModel(werewolf, npc->mBase->mHair, bodyPartStore), ESM::PRT_Hair);
            const ESM::RefId race = werewolf ? ESM::RefId::stringRefId("werewolf") : npc->mBase->mRace;
            const auto& bodyParts = MWRender::getBodyParts(race, female, false, werewolf, bodyPartStore);
            for (size_t part = ESM::PRT_Neck; part < ESM::PRT_Count && part < bodyParts.size(); ++part)
                if (bodyParts[part])
                    add(bodyParts[part]->mModel, part);
            const MWWorld::InventoryStore& inv = cls.getInventoryStore(ptr);
            for (int slot = 0; slot < MWWorld::InventoryStore::Slots; ++slot)
            {
                auto item = inv.getSlot(slot);
                if (item == inv.end())
                    continue;
                const std::vector<ESM::PartReference>* references = nullptr;
                if (item->getTypeName() == typeid(ESM::Clothing).name())
                    references = &item->get<ESM::Clothing>()->mBase->mParts.mParts;
                else if (item->getTypeName() == typeid(ESM::Armor).name())
                    references = &item->get<ESM::Armor>()->mBase->mParts.mParts;
                if (references)
                {
                    for (const auto& reference : *references)
                        if (auto bodypart = MWRender::getBodyPart(false, female, reference, bodyPartStore))
                            add(bodypart->mModel, static_cast<size_t>(reference.mPart));
                }
                else if (slot == MWWorld::InventoryStore::Slot_CarriedRight)
                {
                    add(item->getClass().getModel(*item), ESM::PRT_Weapon);
                    add(MWRender::getSheathedWeaponMesh(*item), 0, Model::Sheathed);
                }
                else if (slot == MWWorld::InventoryStore::Slot_CarriedLeft)
                    add(item->getClass().getModel(*item), ESM::PRT_Shield);
            }
        }
    }

    /// Worker thread item: preload models in a cell.
    class PreloadCell : public vsgUtil::Operation
    {
        bool mIsExterior;
        int mX;
        int mY;
        std::atomic_int mProgress = 0;
        int mProgressRange = 1;
        std::vector<Model> mModels;
        std::vector<Model> mLevelled;
        std::atomic_size_t mNext = 0;
        std::unordered_set<std::string> mSeen;
        std::set<std::string> mLevelledSeen;
        const bool mOnce;
        const MWAnim::Context& mAnimContext;
        Resource::BulletShapeManager* mShapeManager;
        MWRender::LandManager* mLandManager;

    public:
        struct Loaded
        {
            std::set<vsg::ref_ptr<const vsg::Object>> objects;
            std::set<osg::ref_ptr<const osg::Object>> shapes;
            vsg::ref_ptr<vsg::Objects> nodes = vsg::Objects::create(); // these have to be compiled
        };

    private:
        // Keeps everything loaded while the cell counts as preloaded
        Loaded mLoaded;

    public:
        vsg::ref_ptr<vsg::OperationThreads> compileThreads;

        /// Constructor to be called from the main thread.
        /// @param once Read every model once. Otherwise there is a collision shape for each of the objects.
        PreloadCell(MWWorld::CellStore& cell, const MWAnim::Context& animContext,
            Resource::BulletShapeManager* shapeManager, MWRender::LandManager* landManager, bool once)
            : mIsExterior(cell.getCell()->isExterior())
            , mX(cell.getCell()->getGridX())
            , mY(cell.getCell()->getGridY())
            , mOnce(once)
            , mAnimContext(animContext)
            , mShapeManager(shapeManager)
            , mLandManager(landManager)
        {
            cell.forEach(*this);
            mModels.insert(mModels.end(), std::make_move_iterator(mLevelled.begin()), std::make_move_iterator(mLevelled.end()));
            mLevelled.clear();
            mProgressRange = static_cast<int>(mModels.size());
            if (mIsExterior)
                ++mProgressRange;
        }

        // Levelled creatures are spawned by the server a few frames after the cell change. Preload the models of all
        // creatures the player's level allows, reading them then would freeze the game for a moment.
        void collectLevelledCreatures(const ESM::CreatureLevList& list, int playerLevel, int depth)
        {
            const MWWorld::ESMStore& store = MWBase::Environment::get().getWorld()->getStore();
            for (const auto& item : list.mList)
            {
                if (item.mLevel > playerLevel)
                    continue;
                if (const ESM::CreatureLevList* nested = store.get<ESM::CreatureLevList>().search(item.mId))
                {
                    if (depth < 4)
                        collectLevelledCreatures(*nested, playerLevel, depth + 1);
                    continue;
                }
                const ESM::Creature* creature = store.get<ESM::Creature>().search(item.mId);
                if (!creature || creature->mModel.empty() || !mLevelledSeen.insert(item.mId).second)
                    continue;
                addModel("meshes\\" + creature->mModel, true, mLevelled);
            }
        }

        void addModel(std::string model, bool useAnim, std::vector<Model>& models)
        {
            if (mOnce && !mSeen.insert(model).second)
                return;
            // Has to be the same path the scene uses
            if (useAnim)
                model = Misc::ResourceHelpers::correctActorModelPath(
                    model, MWBase::Environment::get().getResourceSystem()->getVFS());
            models.push_back({ useAnim ? Model::Animated : Model::Object, std::move(model) });
        }

        bool operator()(const MWWorld::Ptr& ptr)
        {
            // All NPCs share a few skeletons that are always loaded, see below for the parts of their bodies
            const bool npc = ptr.getTypeName() == typeid(ESM::NPC).name();
            if (npc && !ptr.get<ESM::NPC>()->mBase->mModel.empty())
                mModels.push_back({ Model::Animated, ptr.get<ESM::NPC>()->mBase->mModel });
            else if (!npc)
            {
                std::vector<std::string> models;
                ptr.getClass().getModelsToPreload(ptr, models);
                // The model of a creature is followed by its equipment
                for (size_t i = 0; i < models.size(); ++i)
                    addModel(std::move(models[i]), i == 0 && ptr.getClass().useAnim(), mModels);
            }
            if (ptr.getTypeName() == typeid(ESM::CreatureLevList).name())
            {
                try
                {
                    const MWWorld::Ptr player = MWBase::Environment::get().getWorld()->getPlayerPtr();
                    const int playerLevel = player.isEmpty() ? 1 : player.getClass().getCreatureStats(player).getLevel();
                    collectLevelledCreatures(*ptr.get<ESM::CreatureLevList>()->mBase, playerLevel, 0);
                }
                catch (std::exception&)
                {
                }
            }
            if (npc)
            {
                try
                {
                    collectNpcParts(ptr, mModels);
                }
                catch (std::exception&)
                {
                }
            }
            return true;
        }

        std::atomic_bool abort = false;

        /// Reads the next model that no other thread has taken. Returns false if there is none left.
        bool readNext(Loaded& loaded)
        {
            const size_t index = mNext.fetch_add(1);
            if (abort || index >= mModels.size())
                return false;
            const Model& model = mModels[index];
            try
            {
                switch (model.type)
                {
                    case Model::Part:
                        // Don't compile the parts, every NPC gets its own copy anyway
                        loaded.objects.insert(mAnimContext.readPart(model.path, model.part));
                        break;
                    case Model::Sheathed:
                        loaded.objects.insert(mAnimContext.readNode(model.path));
                        break;
                    case Model::Animated:
                        if (auto anim = mAnimContext.readAnimation(model.path))
                            loaded.objects.insert(anim);
                        [[fallthrough]];
                    case Model::Object:
                        auto node = model.type == Model::Animated ? mAnimContext.readActor(model.path)
                                                                  : mAnimContext.readNode(model.path);
                        if (loaded.objects.insert(node).second)
                            loaded.nodes->children.push_back(node);
                        if (mShapeManager && mOnce)
                            loaded.shapes.insert(mShapeManager->getShape(model.path));
                        else if (mShapeManager)
                            loaded.shapes.insert(mShapeManager->cacheInstance(model.path));
                        break;
                }
            }
            catch (std::exception&)
            {
                // ignore error for now, would spam the log too much
                // error will be shown when visiting the cell
            }
            ++mProgress;
            return true;
        }

        /// Hands the models over to the thread that compiles them
        void compile(Loaded& loaded) const
        {
            if (loaded.nodes->children.empty())
                return;
            compileThreads->add(vsg::ref_ptr{ new vsgUtil::CompileOp(loaded.nodes, mAnimContext.compileContext) });
            loaded.nodes = vsg::Objects::create();
        }

        /// Preload work to be called from the worker thread.
        void operate() override
        {
            if (mIsExterior)
            {
                try
                {
                    mLoaded.objects.insert(mLandManager->getLand(ESM::ExteriorCellLocation(mX, mY)));
                }
                catch (std::exception&) {}
                ++mProgress;
            }
            while (readNext(mLoaded))
            {
            }
            compile(mLoaded);

            try
            {
                // keep these always loaded just in case
                mLoaded.objects.insert(mAnimContext.readActor(mAnimContext.files.baseanim));
                mLoaded.objects.insert(mAnimContext.readActor(mAnimContext.files.baseanimkna));
                mLoaded.objects.insert(mAnimContext.readActor(mAnimContext.files.baseanimfemale));
            }
            catch (std::exception&) {}

            mProgress = mProgressRange;
        }

        float getComplete() const
        {
            if (mProgress == mProgressRange)
                return 1;
            return static_cast<float>(mProgress) / static_cast<float>(mProgressRange);
        }
    };

    /// Worker thread item: help to read the models of cells that are being loaded.
    class LoadCells : public vsgUtil::Operation
    {
        std::vector<vsg::ref_ptr<PreloadCell>> mCells;

    public:
        LoadCells(const std::vector<vsg::ref_ptr<PreloadCell>>& cells)
            : mCells(cells)
        {
        }

        void operate() override
        {
            for (const auto& cell : mCells)
            {
                PreloadCell::Loaded loaded;
                while (cell->readNext(loaded))
                {
                    if (loaded.nodes->children.size() >= 8)
                        cell->compile(loaded);
                }
                cell->compile(loaded);
            }
        }
    };

    CellPreloader::CellPreloader(const MWAnim::Context& animContext, Resource::BulletShapeManager* shapeManager,
        MWRender::LandManager* landManager, vsg::ref_ptr<vsg::OperationThreads> threads)
        : mAnimContext(animContext)
        , mShapeManager(shapeManager)
        , mLandManager(landManager)
        , mCompileThreads(vsg::OperationThreads::create(1))
        , mOperationThreads(threads)
        , mLoadThreads(vsg::OperationThreads::create(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u)))
    {
    }

    CellPreloader::~CellPreloader()
    {
        stopLoading();
        mLoadThreads->stop();
        for (auto& [cell, item] : mPreloadCells)
            item.operation->abort = true;
        for (auto& [cell, item] : mPreloadCells)
            item.operation->wait();
        mPreloadCells.clear();
    }

    void CellPreloader::load(const std::vector<CellStore*>& cells)
    {
        stopLoading();
        for (CellStore* cell : cells)
        {
            const auto found = mPreloadCells.find(cell);
            if (found != mPreloadCells.end() && found->second.operation->getComplete() == 1)
                continue;
            mLoading.emplace_back(new PreloadCell(*cell, mAnimContext, mShapeManager, mLandManager, true));
            mLoading.back()->compileThreads = mCompileThreads;
        }
        if (mLoading.empty())
            return;
        for (size_t i = 0; i < mLoadThreads->threads.size(); ++i)
            mLoadThreads->add(vsg::ref_ptr{ new LoadCells(mLoading) });
    }

    void CellPreloader::stopLoading()
    {
        for (auto& cell : mLoading)
            cell->abort = true;
        mLoading.clear();
    }

    float CellPreloader::preload(CellStore& cell)
    {
        if (cell.getState() == CellStore::State_Unloaded)
        {
            Log(Debug::Error) << "Error: can't preload objects for unloaded cell";
            return 1;
        }

        auto timestamp = std::chrono::steady_clock::now();
        auto found = mPreloadCells.find(&cell);
        if (found != mPreloadCells.end())
        {
            // already preloaded, nothing to do other than updating the timestamp
            found->second.timeStamp = timestamp;
            return found->second.operation->getComplete();
        }

        while (mMaxCacheSize > 0 && mPreloadCells.size() >= mMaxCacheSize)
        {
            // throw out oldest cell to make room
            auto oldestCell = mPreloadCells.begin();
            std::optional<std::chrono::steady_clock::time_point> oldestTimestamp;
            double threshold = 1.0; // seconds
            for (auto it = mPreloadCells.begin(); it != mPreloadCells.end(); ++it)
            {
                if (!oldestTimestamp || it->second.timeStamp < *oldestTimestamp)
                {
                    oldestTimestamp = it->second.timeStamp;
                    oldestCell = it;
                }
            }

            if (std::chrono::duration_cast<std::chrono::duration<double>>(timestamp - *oldestTimestamp).count()
                > threshold)
            {
                oldestCell->second.operation->abort = true;
                mPreloadCells.erase(oldestCell);
            }
            else
                return 1;
        }

        vsg::ref_ptr<PreloadCell> item(new PreloadCell(cell, mAnimContext, mShapeManager, mLandManager, false));
        item->compileThreads = mCompileThreads;
        mOperationThreads->add(item);

        mPreloadCells[&cell] = PreloadEntry{ timestamp, item };
        return 0;
    }

    void CellPreloader::updateCache()
    {
        auto timestamp = std::chrono::steady_clock::now();
        for (auto it = mPreloadCells.begin(); it != mPreloadCells.end();)
        {
            if (mPreloadCells.size() >= mMinCacheSize
                && std::chrono::duration_cast<std::chrono::duration<double>>(timestamp - it->second.timeStamp).count()
                    > mExpiryDelay)
            {
                if (it->second.operation)
                    it->second.operation->abort = true;
                mPreloadCells.erase(it++);
            }
            else
                ++it;
        }
    }

    void CellPreloader::clear()
    {
        stopLoading();
        for (auto it = mPreloadCells.begin(); it != mPreloadCells.end();)
        {
            if (it->second.operation)
                it->second.operation->abort = true;
            mPreloadCells.erase(it++);
        }
    }

    void CellPreloader::setExpiryDelay(double expiryDelay)
    {
        mExpiryDelay = expiryDelay;
    }

    void CellPreloader::setMinCacheSize(unsigned int num)
    {
        mMinCacheSize = num;
    }

    void CellPreloader::setMaxCacheSize(unsigned int num)
    {
        mMaxCacheSize = num;
    }

    unsigned int CellPreloader::getMaxCacheSize() const
    {
        return mMaxCacheSize;
    }

    vsg::ref_ptr<vsg::OperationThreads> CellPreloader::getCompileThreads()
    {
        return mCompileThreads;
    }
}
