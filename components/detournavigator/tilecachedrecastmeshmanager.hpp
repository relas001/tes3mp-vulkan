#ifndef OPENMW_COMPONENTS_DETOURNAVIGATOR_TILECACHEDRECASTMESHMANAGER_H
#define OPENMW_COMPONENTS_DETOURNAVIGATOR_TILECACHEDRECASTMESHMANAGER_H

#include "cachedrecastmeshmanager.hpp"
#include "tileposition.hpp"
#include "settingsutils.hpp"
#include "gettilespositions.hpp"
#include "version.hpp"

#include <components/misc/guarded.hpp>

#include <algorithm>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace DetourNavigator
{
    class TileCachedRecastMeshManager
    {
    public:
        TileCachedRecastMeshManager(const Settings& settings);

        bool addObject(const ObjectId id, const CollisionShape& shape, const btTransform& transform,
                       const AreaType areaType);

        template <class OnChangedTile>
        bool updateObject(const ObjectId id, const CollisionShape& shape, const btTransform& transform,
            const AreaType areaType, OnChangedTile&& onChangedTile)
        {
            const auto object = mObjectsTilesPositions.find(id);
            if (object == mObjectsTilesPositions.end())
                return false;

            // If nothing has changed since the last call, every tile would answer the same
            ObjectTiles& record = object->second;
            const bool snapshotUsable = !record.mNoSkip && &shape.getShape() == record.mShape;
            if (snapshotUsable && record.mSnapshot && !record.mSnapshot->update(transform, areaType))
                return false;

            auto& currentTiles = record.mTiles;
            const auto border = getBorderSize(mSettings);
            bool changed = false;
            std::vector<TilePosition> newTiles;
            {
                auto tiles = mTiles.lock();
                const auto onTilePosition = [&] (const TilePosition& tilePosition)
                {
                    if (std::binary_search(currentTiles.begin(), currentTiles.end(), tilePosition))
                    {
                        newTiles.push_back(tilePosition);
                        if (updateTile(id, transform, areaType, tilePosition, tiles.get()))
                        {
                            onChangedTile(tilePosition);
                            changed = true;
                        }
                    }
                    else if (addTile(id, shape, transform, areaType, tilePosition, border, tiles.get()))
                    {
                        newTiles.push_back(tilePosition);
                        onChangedTile(tilePosition);
                        changed = true;
                    }
                };
                getTilesPositions(shape.getShape(), transform, mSettings, onTilePosition);
                std::sort(newTiles.begin(), newTiles.end());
                for (const auto& tile : currentTiles)
                {
                    if (!std::binary_search(newTiles.begin(), newTiles.end(), tile) && removeTile(id, tile, tiles.get()))
                    {
                        onChangedTile(tile);
                        changed = true;
                    }
                }
            }
            if (changed)
            {
                currentTiles = std::move(newTiles);
                ++mRevision;
            }
            if (snapshotUsable && !record.mSnapshot)
                record.mSnapshot.emplace(shape, transform, areaType);
            return changed;
        }

        std::optional<RemovedRecastMeshObject> removeObject(const ObjectId id);

        bool addWater(const osg::Vec2i& cellPosition, const int cellSize, const btTransform& transform);

        std::optional<RecastMeshManager::Water> removeWater(const osg::Vec2i& cellPosition);

        std::shared_ptr<RecastMesh> getMesh(const TilePosition& tilePosition);

        bool hasTile(const TilePosition& tilePosition);

        template <class Function>
        void forEachTile(Function&& function)
        {
            for (auto& [tilePosition, recastMeshManager] : *mTiles.lock())
                function(tilePosition, *recastMeshManager);
        }

        std::size_t getRevision() const;

        // Changes when a tile is added or removed
        std::size_t getTilesRevision() const { return mTilesRevision; }

        // Calls the function for every tile that has changed and wasn't reported as unchanged since then. Returns true
        // if the tile was reported now.
        template <class Function>
        void forEachChangedTile(Function&& function)
        {
            auto tiles = mTiles.lock();
            std::erase_if(mChangedTiles, [&](const TilePosition& tilePosition) {
                const auto tile = tiles->find(tilePosition);
                if (tile == tiles->end())
                    return true;
                if (!function(tilePosition, *tile->second))
                    return false;
                tile->second->mInChangedList = false;
                return true;
            });
        }

        void reportNavMeshChange(const TilePosition& tilePosition, Version recastMeshVersion, Version navMeshVersion);

    private:
        using TilesMap = std::map<TilePosition, std::shared_ptr<CachedRecastMeshManager>>;

        // Tiles of an object, plus its last state to skip updates that change nothing
        struct ObjectTiles
        {
            std::vector<TilePosition> mTiles;
            const btCollisionShape* mShape = nullptr; // shape passed to addObject, the tiles store it
            std::optional<RecastMeshObject> mSnapshot; // values of the last updateObject
            bool mNoSkip = false; // added twice, the tiles may store different shapes
            bool mRemoved = false; // removed, but the record stays
        };

        const Settings& mSettings;
        Misc::ScopeGuarded<TilesMap> mTiles;
        std::unordered_map<ObjectId, ObjectTiles> mObjectsTilesPositions;
        std::map<osg::Vec2i, std::vector<TilePosition>> mWaterTilesPositions;
        std::size_t mRevision = 0;
        std::size_t mTilesGeneration = 0;
        std::size_t mTilesRevision = 0;
        std::vector<TilePosition> mChangedTiles; // see forEachChangedTile

        void tileChanged(const TilePosition& tilePosition, CachedRecastMeshManager& tile)
        {
            if (tile.mInChangedList)
                return;
            tile.mInChangedList = true;
            mChangedTiles.push_back(tilePosition);
        }

        bool addTile(const ObjectId id, const CollisionShape& shape, const btTransform& transform,
                const AreaType areaType, const TilePosition& tilePosition, float border, TilesMap& tiles);

        bool updateTile(const ObjectId id, const btTransform& transform, const AreaType areaType,
                const TilePosition& tilePosition, TilesMap& tiles);

        std::optional<RemovedRecastMeshObject> removeTile(const ObjectId id, const TilePosition& tilePosition,
                TilesMap& tiles);
    };
}

#endif
