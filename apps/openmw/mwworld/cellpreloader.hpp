#ifndef OPENMW_MWWORLD_CELLPRELOADER_H
#define OPENMW_MWWORLD_CELLPRELOADER_H

#include <chrono>
#include <map>
#include <vector>

#include <vsg/core/ref_ptr.h>

namespace vsg
{
    class OperationThreads;
}
namespace Resource
{
    class BulletShapeManager;
}
namespace MWRender
{
    class LandManager;
}
namespace MWAnim
{
    class Context;
}

namespace MWWorld
{
    class CellStore;

    class PreloadCell;

    /// Loads the models and collision shapes of nearby cells in the background
    class CellPreloader
    {
    public:
        CellPreloader(const MWAnim::Context& animContext, Resource::BulletShapeManager* shapeManager,
            MWRender::LandManager* landManager, vsg::ref_ptr<vsg::OperationThreads> threads);
        ~CellPreloader();

        vsg::ref_ptr<vsg::OperationThreads> getCompileThreads();

        /// Several threads start to read the models of these cells, which are about to be added to the scene. The main
        /// thread doesn't have to wait for that, it only waits for a model that is just being read when it needs it.
        void load(const std::vector<MWWorld::CellStore*>& cells);

        /// Ask a background thread to preload rendering meshes and collision shapes for objects in this cell.
        /// @note The cell itself must be in State_Loaded or State_Preloaded.
        float /*complete*/ preload(MWWorld::CellStore& cell);

        void clear();

        /// Removes preloaded cells that have not had a preload request for a while.
        void updateCache();

        /// How long to keep a preloaded cell in cache after it's no longer requested.
        void setExpiryDelay(double expiryDelay);

        /// The minimum number of preloaded cells before unused cells get thrown out.
        void setMinCacheSize(unsigned int num);

        /// The maximum number of preloaded cells.
        void setMaxCacheSize(unsigned int num);

        unsigned int getMaxCacheSize() const;

    private:
        const MWAnim::Context& mAnimContext;
        Resource::BulletShapeManager* mShapeManager;
        MWRender::LandManager* mLandManager;
        vsg::ref_ptr<vsg::OperationThreads> mCompileThreads;
        vsg::ref_ptr<vsg::OperationThreads> mOperationThreads;
        vsg::ref_ptr<vsg::OperationThreads> mLoadThreads;
        std::vector<vsg::ref_ptr<PreloadCell>> mLoading;

        void stopLoading();

        double mExpiryDelay = 1.0;
        unsigned int mMinCacheSize{};
        unsigned int mMaxCacheSize{};

        struct PreloadEntry
        {
            std::chrono::steady_clock::time_point timeStamp;
            vsg::ref_ptr<PreloadCell> operation;
        };

        // Cells that are currently being preloaded, or have already finished preloading
        std::map<const MWWorld::CellStore*, PreloadEntry> mPreloadCells;
    };
}

#endif
