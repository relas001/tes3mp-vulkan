#ifndef OPENMW_COMPONENTS_DETOURNAVIGATOR_MAKENAVMESH_H
#define OPENMW_COMPONENTS_DETOURNAVIGATOR_MAKENAVMESH_H

#include "offmeshconnectionsmanager.hpp"
#include "navmeshcacheitem.hpp"
#include "tileposition.hpp"
#include "sharednavmesh.hpp"
#include "navmeshtilescache.hpp"

#include <osg/Vec3f>

#include <memory>

class dtNavMesh;

namespace DetourNavigator
{
    class MovingTiles;
    class NavMeshDiskCache;
    class RecastMesh;
    struct Settings;

    inline float getLength(const osg::Vec2i& value)
    {
        return std::sqrt(float(osg::square(value.x()) + osg::square(value.y())));
    }

    inline float getDistance(const TilePosition& lhs, const TilePosition& rhs)
    {
        return getLength(lhs - rhs);
    }

    inline bool shouldAddTile(const TilePosition& changedTile, const TilePosition& playerTile, int maxTiles)
    {
        const auto expectedTilesCount = std::ceil(osg::PI * osg::square(getDistance(changedTile, playerTile)));
        return expectedTilesCount <= maxTiles;
    }

    NavMeshPtr makeEmptyNavMesh(const Settings& settings);

    // movingTiles only for tiles that are built again because objects in them move
    UpdateNavMeshStatus updateNavMesh(const osg::Vec3f& agentHalfExtents,
        const std::shared_ptr<const RecastMesh>& recastMesh, const TilePosition& changedTile,
        const TilePosition& playerTile, const std::vector<OffMeshConnection>& offMeshConnections,
        const Settings& settings, const SharedNavMeshCacheItem& navMeshCacheItem, NavMeshTilesCache& navMeshTilesCache,
        NavMeshDiskCache* navMeshDiskCache, MovingTiles* movingTiles);
}

#endif
