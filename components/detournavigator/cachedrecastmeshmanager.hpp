#ifndef OPENMW_COMPONENTS_DETOURNAVIGATOR_CACHEDRECASTMESHMANAGER_H
#define OPENMW_COMPONENTS_DETOURNAVIGATOR_CACHEDRECASTMESHMANAGER_H

#include "recastmeshmanager.hpp"
#include "version.hpp"

#include <components/misc/guarded.hpp>

#include <mutex>
#include <optional>

namespace DetourNavigator
{
    class CachedRecastMeshManager
    {
    public:
        CachedRecastMeshManager(const Settings& settings, const TileBounds& bounds, std::size_t generation);

        bool addObject(const ObjectId id, const CollisionShape& shape, const btTransform& transform,
                       const AreaType areaType);

        bool updateObject(const ObjectId id, const btTransform& transform, const AreaType areaType);

        bool addWater(const osg::Vec2i& cellPosition, const int cellSize, const btTransform& transform);

        std::optional<RecastMeshManager::Water> removeWater(const osg::Vec2i& cellPosition);

        std::optional<RemovedRecastMeshObject> removeObject(const ObjectId id);

        std::shared_ptr<RecastMesh> getMesh();

        bool isEmpty() const;

        void reportNavMeshChange(Version recastMeshVersion, Version navMeshVersion);

        Version getVersion() const;

        // Same as reportNavMeshChange(getVersion(), Version {0, 0}). Main thread only. Has no effect if the tile hasn't
        // changed since the last report.
        void reportUnchangedTile();

        // Set by TileCachedRecastMeshManager while the tile waits for a report
        bool mInChangedList = false;

    private:
        std::mutex mBuildMutex; // locked before mMutex
        // mImpl is changed by the main thread and read by the AsyncNavMeshUpdater threads
        mutable std::mutex mMutex;
        RecastMeshManager mImpl;
        Misc::ScopeGuarded<std::shared_ptr<RecastMesh>> mCached;
    };
}

#endif
