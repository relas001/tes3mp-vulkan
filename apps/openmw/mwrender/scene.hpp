#ifndef VSGOPENMW_MWRENDER_SCENE_H
#define VSGOPENMW_MWRENDER_SCENE_H

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <vsg/core/ref_ptr.h>
#include <vsg/maths/mat4.h>
#include <vsg/nodes/Group.h>

#include <components/mwanimation/context.hpp>

#include "renderinginterface.hpp"

namespace MWWorld
{
    class CellStore;
}
namespace MWAnim
{
    class Object;
}
namespace vsgUtil
{
    class UpdateThreads;
    class PublishedSwitch;
}
namespace vsg
{
    class Data;
}
namespace MWRender::StaticBatches
{
    class Cells;
}
namespace MWRender
{
    struct MovingObject;
    struct SkinSkip;

    /*
     * Manages attached objects.
     */
    class Scene : public RenderingInterface
    {
        void operator=(const Scene&);
        Scene(const Scene&);
        vsg::ref_ptr<vsgUtil::UpdateThreads> mUpdateThreads;
        using Objects = std::map<MWWorld::Ptr, std::unique_ptr<MWAnim::Object>>;
        struct Cell;
        using CellMap = std::map<const MWWorld::CellStore*, Cell>;
        CellMap mObjectCells;
        CellMap mActorCells;
        // The objects are updated in small batches. When every thread took a whole cell, all others had to wait for
        // the most crowded one.
        struct UpdateBatch
        {
            const std::vector<MWAnim::Object*>* list = nullptr;
            uint32_t begin = 0;
            uint32_t end = 0;
            bool actors = false;
        };
        class BatchRunner;
        std::vector<UpdateBatch> mBatches;
        std::atomic<size_t> mNextBatch{ 0 };
        std::atomic<size_t> mFinishedBatches{ 0 };
        std::vector<vsg::ref_ptr<BatchRunner>> mBatchRunners; // the last one is for the main thread
        float mBatchDt = 0.f;
        bool mUpdating = false;
        void runBatches(BatchRunner& runner);

        // Skipped skins outside of the view, see catchUpLatchedSkins()
        std::unique_ptr<SkinSkip> mLateSkins;
        uint64_t mLateSkinsFrame = 0;

        vsg::ref_ptr<vsgUtil::PublishedSwitch> mActorGroup;
        vsg::ref_ptr<vsgUtil::PublishedSwitch> mObjectGroup;

        // Root matrices of the actors in the previous frame, see collectMovingActors()
        std::unordered_map<const MWAnim::Object*, vsg::dmat4> mMovingPrevious;
        struct ExtentPlans;
        std::unique_ptr<ExtentPlans> mExtentPlans;
        Cell& getOrCreateCell(const MWWorld::Ptr& ptr, bool actor);

        Cell* getCell(const MWWorld::Ptr& ptr, bool actor);
        void addListeners(const MWWorld::Ptr& ptr, MWAnim::Object& anim, bool equipment);
        void removeListeners(const MWWorld::Ptr& ptr);

    public:
        Scene(size_t updateThreads);
        ~Scene();

        MWAnim::Context context;
        MWAnim::Context noParticlesContext;
        vsg::ref_ptr<vsg::Node> getObjects();
        vsg::ref_ptr<vsg::Node> getActors();

        /// @param animated Attempt to load separate keyframes from a .kf file matching the model file?
        /// @param allowLight If false, no lights will be created, and particles systems will be removed.
        void insertModel(
            const MWWorld::Ptr& ptr, const std::string& model, bool allowLight = true) override;

        void insertNPC(const MWWorld::Ptr& ptr) override;
        void insertCreature(const MWWorld::Ptr& ptr, const std::string& model, bool weaponsShields) override;

        MWAnim::Object* getObject(const MWWorld::Ptr& ptr);

        // Finds the actors that have moved since the last frame, or whose bones have moved if they are near. This
        // is needed for motion vectors. extra is the model of the player, which isn't in the cells. Has to be
        // called once per frame after the world was updated.
        void collectMovingActors(uint64_t frame, const MWAnim::Object* extra, const MWWorld::Ptr& extraPtr,
            const vsg::dmat4& viewProjection, std::vector<MovingObject>& out);

        // Hides a single object. OpenMW does this with a node mask, here the mask belongs to the entry in the
        // switch of the cell.
        void setVisible(const MWWorld::Ptr& ptr, bool visible);

        bool removeObject(const MWWorld::Ptr& ptr);
        ///< \return found?

        void removeCell(const MWWorld::CellStore* store);

        void updatePtr(const MWWorld::Ptr& old, const MWWorld::Ptr& cur);

        MWWorld::Ptr getPtr(const vsg::Node* node);
        MWWorld::Ptr getPtr(const vsg::Node* node, CellMap& map);
        // Updates all objects on the update threads. The main thread can do other things until finishUpdate(), but it
        // must not touch the objects.
        void startUpdate(float dt);
        void finishUpdate();
        bool isUpdating() const { return mUpdating; }

        // Sets the bones of all animations with a pending pose, for rays and everything else that reads the models
        // between the game mechanics and the update
        void applyPoses();

        // update() doesn't calculate the skins of actors that were not visible in the last frame. This catches up
        // on those that are in view now, before anything uses them.
        // With keepOutOfView the remaining ones are kept for catchUpLatchedSkins(): the camera can still turn a bit
        // before the frame gets recorded, and then some of them may come into view.
        void catchUpSkins(const vsg::dmat4& viewProj, bool keepOutOfView = false);
        void catchUpLatchedSkins(const vsg::dmat4& viewProj, uint64_t frame);
        // Calculates all skins, for pictures in several directions. Time stands still.
        void updateAll();
        vsg::ref_ptr<vsgUtil::UpdateThreads> getUpdateThreads();

        // Hands over the contents of the cells to the threads that record the frame. Nothing may be recording at
        // this moment.
        void publish();

        // Compiles the new objects in batches, that's a lot cheaper than one by one. Has to be called after
        // publish() and before the frame is recorded.
        void compilePending();
        // Compile everything in the next frame, for the end of a loading screen
        void compileAllPending();
        // Some objects can't be drawn yet
        bool hasPending() const { return !mPendingCompile.empty(); }
        bool completeInNextFrame() const { return mPendingCompile.empty() || mCompileAllPending; }

        // Has to be called after publish() and compilePending()
        void updateStaticBatches();
        const StaticBatches::Cells& objectCells() const;

    private:
        std::vector<vsg::ref_ptr<vsg::Node>> mPendingCompile;
        uint64_t mPendingSince = 0; // the last frame before the first of them was added
        bool mCompileAllPending = false;
        void addPendingCompile(vsg::ref_ptr<vsg::Node> node);
        void hideUncompiled(const vsg::Node* node);
    };

}
#endif
