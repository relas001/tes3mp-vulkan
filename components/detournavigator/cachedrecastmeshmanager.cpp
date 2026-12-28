#include "cachedrecastmeshmanager.hpp"
#include "debug.hpp"
#include "recastmesh.hpp"

namespace DetourNavigator
{
    CachedRecastMeshManager::CachedRecastMeshManager(const Settings& settings, const TileBounds& bounds,
            std::size_t generation)
        : mImpl(settings, bounds, generation)
    {}

    bool CachedRecastMeshManager::addObject(const ObjectId id, const CollisionShape& shape,
                                            const btTransform& transform, const AreaType areaType)
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        if (!mImpl.addObject(id, shape, transform, areaType))
            return false;
        mCached.lock()->reset();
        return true;
    }

    bool CachedRecastMeshManager::updateObject(const ObjectId id, const btTransform& transform, const AreaType areaType)
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        if (!mImpl.updateObject(id, transform, areaType))
            return false;
        mCached.lock()->reset();
        return true;
    }

    std::optional<RemovedRecastMeshObject> CachedRecastMeshManager::removeObject(const ObjectId id)
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        const auto object = mImpl.removeObject(id);
        if (object)
            mCached.lock()->reset();
        return object;
    }

    bool CachedRecastMeshManager::addWater(const osg::Vec2i& cellPosition, const int cellSize,
        const btTransform& transform)
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        if (!mImpl.addWater(cellPosition, cellSize, transform))
            return false;
        mCached.lock()->reset();
        return true;
    }

    std::optional<RecastMeshManager::Water> CachedRecastMeshManager::removeWater(const osg::Vec2i& cellPosition)
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        const auto water = mImpl.removeWater(cellPosition);
        if (water)
            mCached.lock()->reset();
        return water;
    }

    std::shared_ptr<RecastMesh> CachedRecastMeshManager::getMesh()
    {
        // Building takes a while. The main thread can change objects in the meantime, it only needs mMutex.
        const std::lock_guard<std::mutex> build(mBuildMutex);
        std::shared_ptr<RecastMesh> mesh = *mCached.lock();
        if (mesh != nullptr)
            return mesh;
        mesh = mImpl.getMesh();
        const std::lock_guard<std::mutex> lock(mMutex);
        // Don't keep a mesh that is outdated already
        if (mesh->getRevision() == mImpl.getVersion().mRevision)
            *mCached.lock() = mesh;
        return mesh;
    }

    bool CachedRecastMeshManager::isEmpty() const
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        return mImpl.isEmpty();
    }

    void CachedRecastMeshManager::reportNavMeshChange(Version recastMeshVersion, Version navMeshVersion)
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        mImpl.reportNavMeshChange(recastMeshVersion, navMeshVersion);
    }

    Version CachedRecastMeshManager::getVersion() const
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        return mImpl.getVersion();
    }

    void CachedRecastMeshManager::reportUnchangedTile()
    {
        // Only this thread changes the version, so it can be read without a lock
        const Version version = mImpl.getVersionOwnerThread();
        const std::lock_guard<std::mutex> lock(mMutex);
        mImpl.reportNavMeshChange(version, Version {0, 0});
    }
}
