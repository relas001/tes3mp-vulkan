#include "movingtiles.hpp"
#include "recastmesh.hpp"

#include <algorithm>

namespace DetourNavigator
{
    namespace
    {
        // A tile takes about half a megabyte
        constexpr std::size_t sMaxTiles = 64;
    }

    std::unique_ptr<MovingTile> MovingTiles::take(const osg::Vec3f& agentHalfExtents, const TilePosition& position)
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        const auto found = std::find_if(mTiles.begin(), mTiles.end(), [&] (const auto& tile) {
            return tile->mPosition == position && tile->mAgentHalfExtents == agentHalfExtents;
        });
        if (found == mTiles.end())
            return nullptr;
        std::unique_ptr<MovingTile> result = std::move(*found);
        mTiles.erase(found);
        return result;
    }

    void MovingTiles::put(std::unique_ptr<MovingTile> tile)
    {
        std::unique_ptr<MovingTile> dropped;
        const std::lock_guard<std::mutex> lock(mMutex);
        mTiles.push_front(std::move(tile));
        if (mTiles.size() > sMaxTiles)
        {
            dropped = std::move(mTiles.back());
            mTiles.pop_back();
        }
    }
}
